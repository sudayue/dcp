/**
 * @file ExecutionStore.cpp
 * @brief Plugin 进程内异步执行状态存储实现
 */

#include "ExecutionStore.h"

#include <algorithm>
#include <array>
#include <iomanip>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <utility>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

namespace dcp {
namespace {

/**
 * @brief 计算 payload JSON 的 SHA-256 摘要
 * @param payloadJson 原始 JSON 文本
 * @return 小写十六进制摘要
 * @throws std::runtime_error OpenSSL 摘要计算失败时抛出
 */
std::string ComputePayloadDigest(const std::string& payloadJson)
{
    using DigestContext = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    DigestContext context(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1 ||
        EVP_DigestUpdate(context.get(), payloadJson.data(), payloadJson.size()) != 1) {
        throw std::runtime_error("无法初始化 payload 摘要计算");
    }

    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digestLength = 0;
    if (EVP_DigestFinal_ex(context.get(), digest.data(), &digestLength) != 1) {
        throw std::runtime_error("无法完成 payload 摘要计算");
    }

    std::ostringstream digestText;
    digestText << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < digestLength; ++index) {
        digestText << std::setw(2) << static_cast<unsigned int>(digest[index]);
    }
    return digestText.str();
}

}  // namespace

ExecutionStore::ExecutionStore(ExecutionStoreOptions options, ExecutionFunction executionFunction)
    : m_options(std::move(options)), m_executionFunction(std::move(executionFunction))
{
    if (m_options.maxConcurrency == 0) {
        m_options.maxConcurrency = 1;
    }
    m_workers.reserve(m_options.maxConcurrency);
    for (std::size_t index = 0; index < m_options.maxConcurrency; ++index) {
        m_workers.emplace_back(&ExecutionStore::WorkerLoop, this);
    }
}

ExecutionStore::~ExecutionStore()
{
    Shutdown();
}

void ExecutionStore::Shutdown()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stopping) {
            return;
        }
        m_stopping = true;
    }
    m_condition.notify_all();
    for (auto& worker : m_workers) {
        if (worker.joinable()) {
            worker.join();
        }
    }
}

ExecutionStartResult ExecutionStore::Start(const std::string& jobId, const std::string& payloadJson)
{
    if (jobId.empty()) {
        return {ExecutionStartStatus::kInvalid, "job_id 不能为空"};
    }
    if (payloadJson.empty() || payloadJson.size() > m_options.maxPayloadBytes) {
        return {ExecutionStartStatus::kInvalid, "payload_json 为空或超过大小限制"};
    }
    const nlohmann::json payload = nlohmann::json::parse(payloadJson, nullptr, false);
    if (payload.is_discarded() || !payload.is_object()) {
        return {ExecutionStartStatus::kInvalid, "payload_json 必须是 JSON object"};
    }
    std::string payloadDigest;
    try {
        payloadDigest = ComputePayloadDigest(payloadJson);
    } catch (const std::runtime_error& error) {
        return {ExecutionStartStatus::kInvalid, error.what()};
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    CleanupTerminalRecordsLocked(std::chrono::steady_clock::now());
    const auto existingIterator = m_records.find(jobId);
    if (existingIterator != m_records.end()) {
        if (existingIterator->second.payloadDigest == payloadDigest) {
            return {ExecutionStartStatus::kExisting, "Execution 已存在"};
        }
        return {ExecutionStartStatus::kConflict, "job_id 已被不同 payload 使用"};
    }
    if (m_stopping) {
        return {ExecutionStartStatus::kInvalid, "ExecutionStore 正在停止"};
    }

    const std::size_t inFlightExecutions = m_activeExecutions + m_pendingExecutions.size();
    if (inFlightExecutions >= m_options.maxConcurrency + m_options.maxQueueDepth) {
        return {ExecutionStartStatus::kQueueFull, "插件执行队列已满"};
    }

    ExecutionRecord record;
    record.jobId = jobId;
    record.payloadDigest = payloadDigest;
    m_records.emplace(jobId, std::move(record));
    m_pendingExecutions.push_back({jobId, payloadJson});
    m_condition.notify_one();
    return {ExecutionStartStatus::kStarted, "Execution 已启动"};
}

std::optional<ExecutionSnapshot> ExecutionStore::Get(const std::string& jobId)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    CleanupTerminalRecordsLocked(std::chrono::steady_clock::now());
    const auto recordIterator = m_records.find(jobId);
    if (recordIterator == m_records.end()) {
        return std::nullopt;
    }

    const ExecutionRecord& record = recordIterator->second;
    return ExecutionSnapshot{record.jobId, record.state, record.progressPercent, record.result, record.errorMessage};
}

void ExecutionStore::CleanupTerminalRecords()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    CleanupTerminalRecordsLocked(std::chrono::steady_clock::now());
}

void ExecutionStore::WorkerLoop()
{
    while (true) {
        std::string jobId;
        std::string payloadJson;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_condition.wait(lock, [this]() { return m_stopping || !m_pendingExecutions.empty(); });
            if (m_stopping && m_pendingExecutions.empty()) {
                return;
            }

            PendingExecution pendingExecution = std::move(m_pendingExecutions.front());
            m_pendingExecutions.pop_front();
            jobId = std::move(pendingExecution.jobId);
            payloadJson = std::move(pendingExecution.payloadJson);
            auto recordIterator = m_records.find(jobId);
            if (recordIterator == m_records.end()) {
                continue;
            }
            recordIterator->second.state = ExecutionState::kRunning;
            ++m_activeExecutions;
        }

        ExecutionOutcome outcome;
        try {
            if (!m_executionFunction) {
                outcome.errorMessage = "缺少 Execution 执行函数";
            } else {
                outcome = m_executionFunction(jobId, payloadJson);
            }
        } catch (const std::exception& error) {
            outcome.errorMessage = std::string("Execution 执行异常: ") + error.what();
        } catch (...) {
            outcome.errorMessage = "Execution 执行发生未知异常";
        }

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            auto recordIterator = m_records.find(jobId);
            if (recordIterator != m_records.end()) {
                ExecutionRecord& record = recordIterator->second;
                record.state = outcome.success ? ExecutionState::kSucceeded : ExecutionState::kFailed;
                record.progressPercent = 100;
                record.result = std::move(outcome.result);
                record.errorMessage = std::move(outcome.errorMessage);
                record.completedAt = std::chrono::steady_clock::now();
            }
            --m_activeExecutions;
            CleanupTerminalRecordsLocked(std::chrono::steady_clock::now());
        }
    }
}

void ExecutionStore::CleanupTerminalRecordsLocked(std::chrono::steady_clock::time_point now)
{
    for (auto recordIterator = m_records.begin(); recordIterator != m_records.end();) {
        const ExecutionRecord& record = recordIterator->second;
        if (IsTerminal(record.state) && now - record.completedAt >= m_options.terminalTtl) {
            recordIterator = m_records.erase(recordIterator);
        } else {
            ++recordIterator;
        }
    }

    while (true) {
        std::size_t terminalCount = 0;
        auto oldestIterator = m_records.end();
        for (auto recordIterator = m_records.begin(); recordIterator != m_records.end(); ++recordIterator) {
            if (!IsTerminal(recordIterator->second.state)) {
                continue;
            }
            ++terminalCount;
            if (oldestIterator == m_records.end() ||
                recordIterator->second.completedAt < oldestIterator->second.completedAt) {
                oldestIterator = recordIterator;
            }
        }
        if (terminalCount <= m_options.maxTerminalRecords || oldestIterator == m_records.end()) {
            break;
        }
        m_records.erase(oldestIterator);
    }
}

bool ExecutionStore::IsTerminal(ExecutionState state)
{
    return state == ExecutionState::kSucceeded || state == ExecutionState::kFailed;
}

}  // namespace dcp

#include "InputSnapshotWriter.h"

#include <algorithm>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "infra/crypto/Sha256.h"
#include "infra/log/Log.h"

namespace dcp::plugin {
namespace {
// input-<SHA256 十六进制摘要>-<单调时间>-<序号>，三段后缀均由本写入器生成。
constexpr std::string_view kSnapshotPrefix = "input-";
constexpr std::size_t kSnapshotDigestCharacters = 64;
constexpr std::size_t kDigestEnd = kSnapshotPrefix.size() + kSnapshotDigestCharacters;
constexpr std::size_t kTimestampBegin = kDigestEnd + 1;
constexpr std::size_t kMinimumSnapshotStemSize = kTimestampBegin + 3;

std::string_view SnapshotExtension(execution_contract::PayloadEncoding encoding)
{
    switch (encoding) {
        case execution_contract::PayloadEncoding::kUnspecified:
            return {};
        case execution_contract::PayloadEncoding::kJson:
            return ".json";
        case execution_contract::PayloadEncoding::kProtobuf:
            return ".pb";
        case execution_contract::PayloadEncoding::kBinary:
            return ".bin";
    }
    return {};
}

bool IsSnapshotFilename(const std::filesystem::path& path)
{
    if (path.extension() != ".json" && path.extension() != ".pb" && path.extension() != ".bin" &&
        path.extension() != ".tmp") {
        return false;
    }
    const auto stem = path.stem().string();
    if (stem.size() < kMinimumSnapshotStemSize || stem.rfind(kSnapshotPrefix, 0) != 0 || stem[kDigestEnd] != '-') {
        return false;
    }
    if (!std::all_of(stem.begin() + kSnapshotPrefix.size(), stem.begin() + kDigestEnd, [](char value) {
            return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f');
        })) {
        return false;
    }
    const auto separator = stem.find('-', kTimestampBegin);
    if (separator == std::string::npos || separator == kTimestampBegin || separator + 1 == stem.size()) {
        return false;
    }
    const auto isDigit = [](char value) { return value >= '0' && value <= '9'; };
    return std::all_of(
               stem.begin() + kTimestampBegin, stem.begin() + static_cast<std::ptrdiff_t>(separator), isDigit
           ) &&
           std::all_of(stem.begin() + static_cast<std::ptrdiff_t>(separator + 1), stem.end(), isDigit);
}
}  // namespace

InputSnapshotWriter::InputSnapshotWriter(const InputSnapshotOptions& configuration)
    : m_configuration(configuration)
{
    if (!m_configuration.enabled) {
        m_closing = true;
        m_exited = true;
        return;
    }
    if (m_configuration.directory.empty() || m_configuration.queueBytes == 0 || m_configuration.diskBytes == 0 ||
        m_configuration.retention.count() <= 0) {
        throw std::invalid_argument("异步快照配置无效");
    }
    m_worker = std::thread([this] { Run(); });
}

InputSnapshotWriter::~InputSnapshotWriter()
{
    static_cast<void>(Drain(std::chrono::steady_clock::time_point::max()));
}

bool InputSnapshotWriter::TrySubmit(
    const std::string& requestId, const std::string& inputData, execution_contract::PayloadEncoding encoding
) noexcept
{
    if (!m_configuration.enabled) {
        return false;
    }
    try {
        if (SnapshotExtension(encoding).empty()) {
            WARNLOG("跳过异步正文快照：request_id=%s 未知输入编码", requestId.c_str());
            return false;
        }
        const auto limit = m_configuration.queueBytes;
        constexpr auto kSnapshotOverhead = sizeof(Snapshot) + 128;
        if (limit <= kSnapshotOverhead || inputData.size() >= limit - kSnapshotOverhead ||
            requestId.size() > limit - kSnapshotOverhead - inputData.size() - 1) {
            WARNLOG("跳过异步正文快照：request_id=%s 原文超过队列额度", requestId.c_str());
            return false;
        }
        std::unique_lock<std::mutex> lock(m_mutex);
        const auto required = inputData.size() + requestId.size() + 2 + kSnapshotOverhead;
        if (m_closing || required > limit - m_retainedBytes) {
            lock.unlock();
            WARNLOG("跳过异步正文快照：request_id=%s 队列关闭或额度不足", requestId.c_str());
            return false;
        }
        // 快照是可选复制；先取得进程余量，失败不分配正文，也不等待活动任务退额。
        auto memory = m_configuration.memoryBudget ? m_configuration.memoryBudget->TryAcquire(required)
                                                   : std::optional<memory::MemoryLease>{};
        if (m_configuration.memoryBudget && !memory) {
            return false;
        }
        Snapshot snapshot{
            memory ? std::move(*memory) : memory::MemoryLease{}, requestId, inputData, encoding, 0, ++m_sequence
        };
        snapshot.reservedBytes = snapshot.inputData.capacity() + snapshot.requestId.capacity() + 2 + kSnapshotOverhead;
        if (snapshot.reservedBytes > limit - m_retainedBytes ||
            (snapshot.memory && !snapshot.memory.Resize(snapshot.reservedBytes))) {
            lock.unlock();
            WARNLOG("跳过异步正文快照：request_id=%s 实际 capacity 超过队列额度", requestId.c_str());
            return false;
        }
        m_pending.push_back(std::move(snapshot));
        m_retainedBytes += m_pending.back().reservedBytes;
        lock.unlock();
        m_changed.notify_one();
        return true;
    } catch (const std::exception& error) {
        WARNLOG("异步正文快照入队失败：request_id=%s error=%s", requestId.c_str(), error.what());
        return false;
    }
}

bool InputSnapshotWriter::Drain(std::chrono::steady_clock::time_point deadline)
{
    std::lock_guard<std::mutex> drainLock(m_drainMutex);
    std::unique_lock<std::mutex> lock(m_mutex);
    m_closing = true;
    for (const auto& pending : m_pending) {
        m_retainedBytes -= pending.reservedBytes;
    }
    m_pending.clear();
    m_changed.notify_all();
    if (!m_changed.wait_until(lock, deadline, [this] { return m_exited; })) {
        return false;
    }
    lock.unlock();
    if (m_worker.joinable()) {
        m_worker.join();
    }
    return true;
}

void InputSnapshotWriter::Run() noexcept
{
    for (;;) {
        std::optional<Snapshot> snapshot;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            const auto cleanupInterval = std::min(std::chrono::seconds(60), m_configuration.retention);
            m_changed.wait_for(lock, cleanupInterval, [this] { return m_closing || !m_pending.empty(); });
            if (m_closing) {
                m_exited = true;
                m_changed.notify_all();
                return;
            }
            if (!m_pending.empty()) {
                snapshot = std::move(m_pending.front());
                m_pending.pop_front();
            }
        }
        try {
            if (snapshot) {
                Write(*snapshot);
            } else if (std::filesystem::exists(m_configuration.directory)) {
                PrepareDirectory(0);
            }
        } catch (const std::exception& error) {
            if (snapshot) {
                WARNLOG("异步正文快照写入失败：request_id=%s error=%s", snapshot->requestId.c_str(), error.what());
            } else {
                WARNLOG("异步正文快照定期清理失败：error=%s", error.what());
            }
        } catch (...) {
            WARNLOG("异步正文快照写入失败：未知异常");
        }
        if (!snapshot) {
            continue;
        }
        const auto reservedBytes = snapshot->reservedBytes;
        snapshot.reset();
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_retainedBytes -= reservedBytes;
        }
    }
}

void InputSnapshotWriter::PrepareDirectory(std::size_t incomingBytes)
{
    if (incomingBytes > m_configuration.diskBytes) {
        throw std::length_error("原始正文 超过快照磁盘额度");
    }
    std::filesystem::create_directories(m_configuration.directory);
    struct Existing
    {
        std::filesystem::path path;
        std::filesystem::file_time_type modified;
        std::uintmax_t bytes;
    };
    std::optional<Existing> oldest;
    std::uintmax_t retainedBytes = 0;
    const auto now = std::filesystem::file_time_type::clock::now();
    for (const auto& entry : std::filesystem::directory_iterator(m_configuration.directory)) {
        if (entry.is_symlink() || !entry.is_regular_file() || !IsSnapshotFilename(entry.path())) {
            continue;
        }
        const auto modified = entry.last_write_time();
        if (now - modified >= m_configuration.retention) {
            std::filesystem::remove(entry.path());
            continue;
        }
        const auto bytes = entry.file_size();
        if (bytes > std::numeric_limits<std::uintmax_t>::max() - retainedBytes) {
            throw std::length_error("快照磁盘用量溢出");
        }
        retainedBytes += bytes;
        if (!oldest || modified < oldest->modified) {
            oldest = Existing{entry.path(), modified, bytes};
        }
    }
    // 目录中文件数量不受正文字节数约束；每次只保留最旧项，避免建立无界文件索引。
    while (retainedBytes > m_configuration.diskBytes - incomingBytes && oldest) {
        std::filesystem::remove(oldest->path);
        retainedBytes -= oldest->bytes;
        oldest.reset();
        if (retainedBytes <= m_configuration.diskBytes - incomingBytes) {
            return;
        }
        for (const auto& entry : std::filesystem::directory_iterator(m_configuration.directory)) {
            if (entry.is_symlink() || !entry.is_regular_file() || !IsSnapshotFilename(entry.path())) {
                continue;
            }
            const auto modified = entry.last_write_time();
            if (!oldest || modified < oldest->modified) {
                oldest = Existing{entry.path(), modified, entry.file_size()};
            }
        }
    }
}

void InputSnapshotWriter::Write(const Snapshot& snapshot)
{
    PrepareDirectory(snapshot.inputData.size());
    const auto digest = crypto::Sha256::Calculate(snapshot.requestId);
    const auto timestamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto stem = std::string(kSnapshotPrefix) + digest + "-" + std::to_string(timestamp) + "-" +
                      std::to_string(snapshot.sequence);
    const auto finalPath = m_configuration.directory / (stem + std::string(SnapshotExtension(snapshot.encoding)));
    const auto temporaryPath = m_configuration.directory / (stem + ".tmp");
    try {
        std::ofstream stream(temporaryPath, std::ios::binary | std::ios::trunc);
        stream.exceptions(std::ios::failbit | std::ios::badbit);
        stream.write(snapshot.inputData.data(), static_cast<std::streamsize>(snapshot.inputData.size()));
        stream.close();
        std::filesystem::rename(temporaryPath, finalPath);
        INFOLOG(
            "异步正文快照已保存：request_id=%s file=%s bytes=%zu", snapshot.requestId.c_str(),
            finalPath.string().c_str(), snapshot.inputData.size()
        );
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporaryPath, ignored);
        throw;
    }
}
}  // namespace dcp::plugin

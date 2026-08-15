/**
 * @file PluginRuntime.cpp
 * @brief 统一 Plugin Runtime 实现：共享准入、执行调度与有界终态保留
 */

#include "PluginRuntime.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <brpc/closure_guard.h>
#include <google/protobuf/util/json_util.h>

#include "plugins/PluginConstants.h"

namespace dcp::plugin {

namespace {

void WriteStatus(dcp::v1::OperationCode code, const std::string& message, dcp::v1::OperationStatus* status)
{
    status->set_code(code);
    status->set_message(message);
}

bool ParseResultJson(const std::string& resultJson, google::protobuf::Struct* result)
{
    if (resultJson.empty()) {
        return false;
    }
    return google::protobuf::util::JsonStringToMessage(resultJson, result).ok();
}

dcp::plugin::v1::ExecutionState ToProtoState(int state)
{
    switch (state) {
        case 1:
            return dcp::plugin::v1::EXECUTION_STATE_PENDING;
        case 2:
            return dcp::plugin::v1::EXECUTION_STATE_RUNNING;
        case 3:
            return dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED;
        case 4:
            return dcp::plugin::v1::EXECUTION_STATE_FAILED;
    }
    return dcp::plugin::v1::EXECUTION_STATE_UNSPECIFIED;
}

dcp::v1::OperationCode ToOperationCode(PluginCalculateStatus status)
{
    switch (status) {
        case PluginCalculateStatus::kSuccess:
            return dcp::v1::OPERATION_CODE_OK;
        case PluginCalculateStatus::kInvalidArgument:
            return dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;
        case PluginCalculateStatus::kUnavailable:
            return dcp::v1::OPERATION_CODE_UNAVAILABLE;
        case PluginCalculateStatus::kFailed:
            return dcp::v1::OPERATION_CODE_INTERNAL_ERROR;
    }
    return dcp::v1::OPERATION_CODE_INTERNAL_ERROR;
}

}  // namespace

struct PluginRuntime::Impl
{
    using Clock = std::chrono::steady_clock;

    enum class RecordState
    {
        kPending = 1,
        kRunning = 2,
        kSucceeded = 3,
        kFailed = 4,
    };

    struct ExecutionRecord
    {
        std::string jobId;
        RecordState state = RecordState::kPending;
        std::uint32_t progressPercent = 0;
        google::protobuf::Struct result;
        std::string errorMessage;
        Clock::time_point terminalAt{};
        std::size_t resultBytes = 0;
        bool terminal = false;
    };

    struct QueueItem
    {
        std::string jobId;
        std::string payloadJson;
    };

    enum class PermitKind
    {
        kSync,
        kAsync,
    };

    class ExecutionPermit
    {
    public:
        ExecutionPermit(Impl& runtime, PermitKind kind, const std::string* jobId = nullptr)
            : m_runtime(runtime), m_kind(kind)
        {
            std::unique_lock<std::mutex> lock(m_runtime.mutex);
            m_runtime.permitCondition.wait(
                lock, [this]() { return m_runtime.stopping || m_runtime.activeCount < m_runtime.options.maxRunning; });

            if (m_runtime.stopping) {
                m_runtime.ReleaseWaitingLocked(m_kind);
                return;
            }
            if (jobId != nullptr) {
                auto record = m_runtime.records.find(*jobId);
                if (record == m_runtime.records.end() || record->second.state != RecordState::kPending) {
                    m_runtime.ReleaseWaitingLocked(m_kind);
                    return;
                }
                record->second.state = RecordState::kRunning;
            }
            m_runtime.ReleaseWaitingLocked(m_kind);
            ++m_runtime.activeCount;
            m_acquired = true;
        }

        ~ExecutionPermit()
        {
            if (m_acquired) {
                m_runtime.ReleasePermit();
            }
        }

        ExecutionPermit(const ExecutionPermit&) = delete;
        ExecutionPermit& operator=(const ExecutionPermit&) = delete;

        bool Acquired() const noexcept { return m_acquired; }

    private:
        Impl& m_runtime;
        PermitKind m_kind;
        bool m_acquired = false;
    };

    Impl(std::unique_ptr<PluginExecutor> executor, PluginRuntimeOptions options)
        : executor(std::move(executor)), options(std::move(options))
    {
        if (this->options.maxRunning == 0) {
            this->options.maxRunning = 1;
        }
        if (this->options.cleanupBatchSize == 0) {
            this->options.cleanupBatchSize = 1;
        }
        if (!this->options.clockNow) {
            this->options.clockNow = []() { return Clock::now(); };
        }
        workers.reserve(this->options.maxRunning);
        try {
            for (std::size_t index = 0; index < this->options.maxRunning; ++index) {
                workers.emplace_back(&Impl::WorkerLoop, this);
            }
        } catch (...) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                stopping = true;
            }
            condition.notify_all();
            for (auto& worker : workers) {
                if (worker.joinable()) {
                    worker.join();
                }
            }
            throw;
        }
    }

    ~Impl() { Shutdown(); }

    Clock::time_point Now() const { return options.clockNow(); }

    std::size_t InFlightLocked() const { return activeCount + waitingSync + acceptedNotRunning; }

    bool TryAdmitSyncLocked()
    {
        CleanupTerminalLocked(Now());
        if (stopping || InFlightLocked() >= options.maxRunning + options.maxQueued) {
            return false;
        }
        ++waitingSync;
        return true;
    }

    void ReleaseWaitingLocked(PermitKind kind)
    {
        std::size_t& waiting = kind == PermitKind::kSync ? waitingSync : acceptedNotRunning;
        if (waiting > 0) {
            --waiting;
        }
    }

    void MarkTerminalLocked(ExecutionRecord& record, RecordState state, std::string error,
                            google::protobuf::Struct result = {})
    {
        if (record.terminal) {
            terminalResultBytes -= std::min(terminalResultBytes, record.resultBytes);
        } else {
            record.terminal = true;
            terminalOrder.push_back(record.jobId);
        }
        record.state = state;
        record.progressPercent = 100;
        record.errorMessage = std::move(error);
        record.result = std::move(result);
        record.resultBytes = record.state == RecordState::kSucceeded ? record.result.ByteSizeLong() : 0;
        record.terminalAt = Now();
        terminalResultBytes += record.resultBytes;
        CleanupTerminalLocked(record.terminalAt);
    }

    bool RemoveOldestTerminalLocked()
    {
        while (!terminalOrder.empty()) {
            const std::string jobId = std::move(terminalOrder.front());
            terminalOrder.pop_front();
            auto record = records.find(jobId);
            if (record == records.end() || !record->second.terminal) {
                continue;
            }
            terminalResultBytes -= std::min(terminalResultBytes, record->second.resultBytes);
            records.erase(record);
            return true;
        }
        return false;
    }

    void CleanupTerminalLocked(Clock::time_point now)
    {
        std::size_t removedByAge = 0;
        while (!terminalOrder.empty() && removedByAge < options.cleanupBatchSize) {
            auto record = records.find(terminalOrder.front());
            if (record == records.end() || !record->second.terminal) {
                terminalOrder.pop_front();
                continue;
            }
            if (options.terminalRetention.count() > 0 && record->second.terminalAt + options.terminalRetention > now) {
                break;
            }
            RemoveOldestTerminalLocked();
            ++removedByAge;
        }

        while (terminalOrder.size() > options.maxTerminalExecutions ||
               terminalResultBytes > options.maxTotalResultBytes) {
            if (!RemoveOldestTerminalLocked()) {
                break;
            }
        }
    }

    void Shutdown()
    {
        {
            std::unique_lock<std::mutex> lock(mutex);
            if (stopped) {
                return;
            }
            if (stopping) {
                shutdownCondition.wait(lock, [this]() { return stopped; });
                return;
            }
            stopping = true;
            std::vector<std::string> pendingJobs;
            pendingJobs.reserve(records.size());
            for (const auto& entry : records) {
                if (entry.second.state == RecordState::kPending) {
                    pendingJobs.push_back(entry.first);
                }
            }
            for (const auto& jobId : pendingJobs) {
                auto record = records.find(jobId);
                if (record != records.end() && record->second.state == RecordState::kPending) {
                    MarkTerminalLocked(record->second, RecordState::kFailed, "Plugin runtime stopping");
                }
            }
            acceptedNotRunning = 0;
            queue.clear();
        }
        condition.notify_all();
        permitCondition.notify_all();
        for (auto& worker : workers) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        {
            std::unique_lock<std::mutex> lock(mutex);
            shutdownCondition.wait(lock, [this]() { return activeCount == 0 && waitingSync == 0; });
            stopped = true;
        }
        shutdownCondition.notify_all();
    }

    bool ValidateInstance(const std::string& instanceId, dcp::v1::OperationStatus* status) const
    {
        if (instanceId == options.instanceId) {
            return true;
        }
        WriteStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "instance_id 不匹配", status);
        return false;
    }

    void ReleasePermit()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (activeCount > 0) {
                --activeCount;
            }
        }
        permitCondition.notify_all();
        shutdownCondition.notify_all();
    }

    PluginExecuteResult ExecutePayload(std::string_view payloadJson) noexcept
    {
        try {
            return executor->Execute(payloadJson);
        } catch (const std::exception& exception) {
            return {false, {}, "执行器异常: " + std::string(exception.what())};
        } catch (...) {
            return {false, {}, "执行器发生未知异常"};
        }
    }

    void WorkerLoop()
    {
        while (true) {
            QueueItem item;
            {
                std::unique_lock<std::mutex> lock(mutex);
                condition.wait(lock, [this]() { return stopping || !queue.empty(); });
                if (stopping) {
                    return;
                }
                item = std::move(queue.front());
                queue.pop_front();
            }

            ExecutionPermit permit(*this, PermitKind::kAsync, &item.jobId);
            if (!permit.Acquired()) {
                if (stopping) {
                    return;
                }
                continue;
            }
            const PluginExecuteResult executeResult = ExecutePayload(item.payloadJson);

            std::lock_guard<std::mutex> lock(mutex);
            auto record = records.find(item.jobId);
            if (record == records.end()) {
                continue;
            }
            if (!executeResult.success) {
                MarkTerminalLocked(record->second, RecordState::kFailed,
                                   executeResult.errorMessage.empty() ? "执行失败" : executeResult.errorMessage);
                continue;
            }
            google::protobuf::Struct parsedResult;
            if (!ParseResultJson(executeResult.resultJson, &parsedResult) ||
                parsedResult.ByteSizeLong() > options.maxResultBytes) {
                MarkTerminalLocked(record->second, RecordState::kFailed, "执行结果无效或超过大小限制");
                continue;
            }
            MarkTerminalLocked(record->second, RecordState::kSucceeded, {}, std::move(parsedResult));
        }
    }

    std::unique_ptr<PluginExecutor> executor;
    PluginRuntimeOptions options;
    mutable std::mutex mutex;
    std::condition_variable condition;
    std::condition_variable permitCondition;
    std::condition_variable shutdownCondition;
    bool stopping = false;
    bool stopped = false;
    std::size_t activeCount = 0;
    std::size_t waitingSync = 0;
    std::size_t acceptedNotRunning = 0;
    std::size_t terminalResultBytes = 0;
    std::deque<QueueItem> queue;
    std::deque<std::string> terminalOrder;
    std::unordered_map<std::string, ExecutionRecord> records;
    std::vector<std::thread> workers;
};

PluginRuntime::PluginRuntime(std::unique_ptr<PluginExecutor> executor, PluginRuntimeOptions options)
    : m_impl(std::make_unique<Impl>(std::move(executor), std::move(options)))
{
}

PluginRuntime::~PluginRuntime() = default;

void PluginRuntime::Handshake(google::protobuf::RpcController* controller,
                              const dcp::plugin::v1::PluginHandshakeRequest* request,
                              dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);
    if (request->protocol_version() != kPluginProtocolVersion) {
        WriteStatus(dcp::v1::OPERATION_CODE_NOT_SUPPORTED,
                    "协议版本不匹配：收到 " + std::to_string(request->protocol_version()) + "，期望 " +
                        std::to_string(kPluginProtocolVersion),
                    response->mutable_status());
        return;
    }
    const auto& descriptor = m_impl->executor->Descriptor();
    WriteStatus(dcp::v1::OPERATION_CODE_OK, "Handshake 成功", response->mutable_status());
    response->set_protocol_version(kPluginProtocolVersion);
    response->set_instance_id(m_impl->options.instanceId);
    response->set_contract_digest(descriptor.contractDigest);
}

void PluginRuntime::CalculateExecution(google::protobuf::RpcController* controller,
                                       const dcp::plugin::v1::CalculateExecutionRequest* request,
                                       dcp::plugin::v1::CalculateExecutionResponse* response,
                                       google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);
    if (!m_impl->ValidateInstance(request->instance_id(), response->mutable_status())) {
        return;
    }
    const PluginCalculateResult calculateResult = Calculate(request->payload_json());
    WriteStatus(ToOperationCode(calculateResult.status), calculateResult.message, response->mutable_status());
    if (calculateResult.status != PluginCalculateStatus::kSuccess) {
        return;
    }
    google::protobuf::Struct parsedResult;
    ParseResultJson(calculateResult.data, &parsedResult);
    response->mutable_result()->CopyFrom(parsedResult);
}

PluginCalculateResult PluginRuntime::Calculate(std::string_view data)
{
    if (data.empty() || data.size() > m_impl->options.maxPayloadBytes) {
        return {PluginCalculateStatus::kInvalidArgument, {}, "payload_json 为空或超过大小限制"};
    }
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (!m_impl->TryAdmitSyncLocked()) {
            return {PluginCalculateStatus::kUnavailable, {}, m_impl->stopping ? "Runtime 正在停止" : "执行队列已满"};
        }
    }

    Impl::ExecutionPermit permit(*m_impl, Impl::PermitKind::kSync);
    if (!permit.Acquired()) {
        return {PluginCalculateStatus::kUnavailable, {}, "Runtime 正在停止"};
    }
    const PluginExecuteResult executeResult = m_impl->ExecutePayload(data);
    if (!executeResult.success) {
        return {PluginCalculateStatus::kFailed,
                {},
                executeResult.errorMessage.empty() ? "执行失败" : executeResult.errorMessage};
    }
    google::protobuf::Struct parsedResult;
    if (!ParseResultJson(executeResult.resultJson, &parsedResult)) {
        return {PluginCalculateStatus::kFailed, {}, "执行结果必须为 JSON object"};
    }
    if (parsedResult.ByteSizeLong() > m_impl->options.maxResultBytes) {
        return {PluginCalculateStatus::kFailed, {}, "执行结果超过大小限制"};
    }
    return {PluginCalculateStatus::kSuccess, executeResult.resultJson, "ok"};
}

const PluginDescriptor& PluginRuntime::Descriptor() const noexcept
{
    return m_impl->executor->Descriptor();
}

void PluginRuntime::StartExecution(google::protobuf::RpcController* controller,
                                   const dcp::plugin::v1::StartExecutionRequest* request,
                                   dcp::plugin::v1::StartExecutionResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);
    if (!m_impl->ValidateInstance(request->instance_id(), response->mutable_status())) {
        return;
    }
    if (request->job_id().empty()) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "job_id 不能为空", response->mutable_status());
        return;
    }
    if (request->payload_json().empty() || request->payload_json().size() > m_impl->options.maxPayloadBytes) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "payload_json 为空或超过大小限制",
                    response->mutable_status());
        return;
    }

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->CleanupTerminalLocked(m_impl->Now());
    if (m_impl->stopping) {
        WriteStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "Runtime 正在停止", response->mutable_status());
        return;
    }
    if (m_impl->records.count(request->job_id()) != 0) {
        WriteStatus(dcp::v1::OPERATION_CODE_ALREADY_EXISTS, "job_id 已存在", response->mutable_status());
        return;
    }
    if (m_impl->InFlightLocked() >= m_impl->options.maxRunning + m_impl->options.maxQueued) {
        WriteStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "执行队列已满", response->mutable_status());
        return;
    }

    Impl::ExecutionRecord record;
    record.jobId = request->job_id();
    m_impl->records.emplace(request->job_id(), std::move(record));
    m_impl->queue.push_back({request->job_id(), request->payload_json()});
    ++m_impl->acceptedNotRunning;
    m_impl->condition.notify_one();
    WriteStatus(dcp::v1::OPERATION_CODE_OK, "Execution 已启动", response->mutable_status());
}

void PluginRuntime::GetExecution(google::protobuf::RpcController* controller,
                                 const dcp::plugin::v1::GetExecutionRequest* request,
                                 dcp::plugin::v1::GetExecutionResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);
    if (!m_impl->ValidateInstance(request->instance_id(), response->mutable_status())) {
        return;
    }

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->CleanupTerminalLocked(m_impl->Now());
    const auto record = m_impl->records.find(request->job_id());
    if (record == m_impl->records.end()) {
        WriteStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "Execution 不存在", response->mutable_status());
        return;
    }
    WriteStatus(dcp::v1::OPERATION_CODE_OK, record->second.errorMessage, response->mutable_status());
    response->set_job_id(record->second.jobId);
    response->set_state(ToProtoState(static_cast<int>(record->second.state)));
    response->set_progress_percent(record->second.progressPercent);
    if (record->second.state == Impl::RecordState::kSucceeded) {
        response->mutable_result()->CopyFrom(record->second.result);
    }
}

void PluginRuntime::HealthCheck(google::protobuf::RpcController* controller,
                                const dcp::plugin::v1::PluginHealthCheckRequest* request,
                                dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    (void)request;
    brpc::ClosureGuard guard(done);
    std::string healthError;
    if (m_impl->executor->Healthy(healthError)) {
        WriteStatus(dcp::v1::OPERATION_CODE_OK, "健康", response->mutable_status());
    } else {
        WriteStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, healthError.empty() ? "健康检查失败" : healthError,
                    response->mutable_status());
    }
}

void PluginRuntime::Stop()
{
    m_impl->Shutdown();
}

const std::string& PluginRuntime::InstanceId() const noexcept
{
    return m_impl->options.instanceId;
}

}  // namespace dcp::plugin

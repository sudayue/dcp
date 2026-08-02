/**
 * @file PluginRuntime.cpp
 * @brief 统一 Plugin Runtime 实现：RPC 服务 + 同步/异步执行 + 容量控制
 */

#include "PluginRuntime.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <brpc/closure_guard.h>
#include <google/protobuf/util/json_util.h>

#include "Log/Log.h"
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
    const auto parseStatus = google::protobuf::util::JsonStringToMessage(resultJson, result);
    return parseStatus.ok();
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

}  // namespace

struct PluginRuntime::Impl
{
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
    };

    struct QueueItem
    {
        std::string jobId;
        std::string payloadJson;
    };

    class ExecutionPermit
    {
    public:
        explicit ExecutionPermit(Impl& runtime, const std::string* jobId = nullptr) : m_runtime(runtime)
        {
            std::unique_lock<std::mutex> lock(m_runtime.mutex);
            m_runtime.permitCondition.wait(
                lock, [this]() { return m_runtime.stopping || m_runtime.activeCount < m_runtime.options.maxRunning; });
            if (m_runtime.stopping) {
                return;
            }

            if (jobId != nullptr) {
                auto recordIterator = m_runtime.records.find(*jobId);
                if (recordIterator == m_runtime.records.end() ||
                    recordIterator->second.state != RecordState::kPending) {
                    return;
                }
                recordIterator->second.state = RecordState::kRunning;
                if (m_runtime.acceptedNotRunning > 0) {
                    --m_runtime.acceptedNotRunning;
                }
            }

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
        bool m_acquired = false;
    };

    Impl(std::unique_ptr<PluginExecutor> executor, PluginRuntimeOptions options)
        : executor(std::move(executor)), options(std::move(options))
    {
        if (this->options.maxRunning == 0) {
            this->options.maxRunning = 1;
        }
        workers.reserve(this->options.maxRunning);
        for (std::size_t index = 0; index < this->options.maxRunning; ++index) {
            workers.emplace_back(&Impl::WorkerLoop, this);
        }
    }

    ~Impl() { Shutdown(); }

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
            for (auto& [jobId, record] : records) {
                (void)jobId;
                if (record.state == RecordState::kPending) {
                    record.state = RecordState::kFailed;
                    record.progressPercent = 100;
                    record.errorMessage = "Plugin runtime stopping";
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
            shutdownCondition.wait(lock, [this]() { return activeCount == 0; });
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
        permitCondition.notify_one();
        shutdownCondition.notify_all();
    }

    PluginExecuteResult ExecutePayload(const std::string& payloadJson) noexcept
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
                if (stopping && queue.empty()) {
                    return;
                }
                if (stopping) {
                    return;
                }
                item = std::move(queue.front());
                queue.pop_front();
            }

            ExecutionPermit permit(*this, &item.jobId);
            if (!permit.Acquired()) {
                return;
            }
            const PluginExecuteResult executeResult = ExecutePayload(item.payloadJson);

            {
                std::lock_guard<std::mutex> lock(mutex);
                auto recordIterator = records.find(item.jobId);
                if (recordIterator != records.end()) {
                    ExecutionRecord& record = recordIterator->second;
                    record.progressPercent = 100;
                    if (executeResult.success) {
                        google::protobuf::Struct parsedResult;
                        if (ParseResultJson(executeResult.resultJson, &parsedResult) &&
                            parsedResult.ByteSizeLong() <= options.maxResultBytes) {
                            record.state = RecordState::kSucceeded;
                            record.result = std::move(parsedResult);
                        } else {
                            record.state = RecordState::kFailed;
                            record.errorMessage = "执行结果无效或超过大小限制";
                        }
                    } else {
                        record.state = RecordState::kFailed;
                        record.errorMessage =
                            executeResult.errorMessage.empty() ? "执行失败" : executeResult.errorMessage;
                    }
                }
            }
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
    std::size_t acceptedNotRunning = 0;
    std::deque<QueueItem> queue;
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

    if (request->payload_json().empty() || request->payload_json().size() > m_impl->options.maxPayloadBytes) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "payload_json 为空或超过大小限制",
                    response->mutable_status());
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->stopping) {
            WriteStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "Runtime 正在停止", response->mutable_status());
            return;
        }
    }

    PluginRuntime::Impl::ExecutionPermit permit(*m_impl);
    if (!permit.Acquired()) {
        WriteStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "Runtime 正在停止", response->mutable_status());
        return;
    }
    const PluginExecuteResult executeResult = m_impl->ExecutePayload(request->payload_json());

    if (!executeResult.success) {
        WriteStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR,
                    executeResult.errorMessage.empty() ? "执行失败" : executeResult.errorMessage,
                    response->mutable_status());
        return;
    }

    google::protobuf::Struct parsedResult;
    if (!ParseResultJson(executeResult.resultJson, &parsedResult)) {
        WriteStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, "执行结果必须为 JSON object", response->mutable_status());
        return;
    }
    if (parsedResult.ByteSizeLong() > m_impl->options.maxResultBytes) {
        WriteStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, "执行结果超过大小限制", response->mutable_status());
        return;
    }

    WriteStatus(dcp::v1::OPERATION_CODE_OK, "ok", response->mutable_status());
    response->mutable_result()->CopyFrom(parsedResult);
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
    if (m_impl->stopping) {
        WriteStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "Runtime 正在停止", response->mutable_status());
        return;
    }

    if (m_impl->records.count(request->job_id()) != 0) {
        WriteStatus(dcp::v1::OPERATION_CODE_ALREADY_EXISTS, "job_id 已存在", response->mutable_status());
        return;
    }

    const std::size_t inFlight = m_impl->activeCount + m_impl->acceptedNotRunning;
    if (inFlight >= m_impl->options.maxRunning + m_impl->options.maxQueued) {
        WriteStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "执行队列已满", response->mutable_status());
        return;
    }

    PluginRuntime::Impl::ExecutionRecord record;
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
    const auto recordIterator = m_impl->records.find(request->job_id());
    if (recordIterator == m_impl->records.end()) {
        WriteStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "Execution 不存在", response->mutable_status());
        return;
    }

    const auto& record = recordIterator->second;
    WriteStatus(dcp::v1::OPERATION_CODE_OK, record.errorMessage, response->mutable_status());
    response->set_job_id(record.jobId);
    response->set_state(ToProtoState(static_cast<int>(record.state)));
    response->set_progress_percent(record.progressPercent);
    if (record.state == PluginRuntime::Impl::RecordState::kSucceeded) {
        response->mutable_result()->CopyFrom(record.result);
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

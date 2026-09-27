/**
 * @file WorkerClient.cpp
 * @brief Master 到 Worker v2 异步计算客户端实现
 */

#include "WorkerClient.h"

#include <algorithm>
#include <cerrno>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/errno.pb.h>
#include <bthread/mutex.h>

#include "Log/Log.h"
#include "worker_execution_v2.pb.h"

namespace dcp {
struct WorkerClient::Impl
{
    explicit Impl(WorkerClientOptions options) : m_options(std::move(options)) {}
    WorkerClientOptions m_options;
    mutable bthread::Mutex m_mutex;
    std::map<ChannelKey, std::shared_ptr<ChannelEntry>> m_channels;
};
WorkerClient::ChannelEntry::ChannelEntry() : channel(std::make_unique<brpc::Channel>()) {}
WorkerClient::ChannelEntry::~ChannelEntry() = default;
WorkerClient::~WorkerClient() = default;

namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

ExecutionOutcome FromResponse(const dcp::worker::v2::WorkerCalculateResponse& response)
{
    using ProtoResponse = dcp::worker::v2::WorkerCalculateResponse;
    if (response.success() && response.error_code() != ProtoResponse::UNSPECIFIED) {
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, "Worker Calculate 响应字段冲突");
    }
    if (response.error_code() == ProtoResponse::UNSPECIFIED) {
        return response.success() ? ExecutionOutcome::Succeeded(response.data(), response.message())
                                  : ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, response.message());
    }

    ExecutionCode code = ExecutionCode::kInternal;
    switch (response.error_code()) {
        case ProtoResponse::INSTANCE_MISMATCH:
            code = ExecutionCode::kInstanceMismatch;
            break;
        case ProtoResponse::INVALID_ARGUMENT:
            code = ExecutionCode::kInvalidArgument;
            break;
        case ProtoResponse::NOT_FOUND:
            code = ExecutionCode::kNotFound;
            break;
        case ProtoResponse::UNAVAILABLE:
            code = ExecutionCode::kUnavailable;
            break;
        case ProtoResponse::EXECUTION_FAILED:
            code = ExecutionCode::kExecutionFailed;
            break;
        case ProtoResponse::TIMEOUT:
            code = ExecutionCode::kTimeout;
            break;
        case ProtoResponse::INTERNAL_ERROR:
        case ProtoResponse::UNSPECIFIED:
        default:
            code = ExecutionCode::kInternal;
            break;
    }
    // 仅模型计算失败（EXECUTION_FAILED）可能携带失败结果/诊断，其余结构化错误只带 message
    if (code == ExecutionCode::kExecutionFailed) {
        return ExecutionOutcome::Failed(code, response.message(), response.data());
    }
    return ExecutionOutcome::Failed(code, response.message());
}

}  // namespace

WorkerClient::WorkerClient(WorkerClientOptions options) : m_impl(std::make_shared<Impl>(options))
{
    m_impl->m_options.connectTimeoutMs = std::max(1, m_impl->m_options.connectTimeoutMs);
    m_impl->m_options.timeoutMs = std::max(1, m_impl->m_options.timeoutMs);
}

std::shared_ptr<WorkerClient::ChannelEntry> WorkerClient::GetChannel(const WorkerDispatchTarget& target)
{
    if (target.endpoint.empty()) {
        return nullptr;
    }
    const ChannelKey key{target.endpoint, target.workerInstanceId};
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
        const auto existingChannel = m_impl->m_channels.find(key);
        if (existingChannel != m_impl->m_channels.end()) {
            return existingChannel->second;
        }
    }

    auto entry = std::make_shared<ChannelEntry>();
    brpc::ChannelOptions options;
    options.connection_type = brpc::CONNECTION_TYPE_POOLED;
    options.connect_timeout_ms = m_impl->m_options.connectTimeoutMs;
    options.timeout_ms = m_impl->m_options.timeoutMs;
    options.max_retry = 0;
    if (entry->channel->Init(target.endpoint.c_str(), &options) != 0) {
        ERRLOG("无法初始化 Worker v2 Channel: endpoint=%s", target.endpoint.c_str());
        return nullptr;
    }

    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    return m_impl->m_channels.emplace(key, std::move(entry)).first->second;
}

void WorkerClient::CalculateAsync(WorkerDispatchTarget target, execution_contract::ExecutionCommand command,
                                  execution_contract::ExecutionDone done)
{
    if (!done) {
        throw std::invalid_argument("计算完成函数不得为空");
    }
    struct RpcCall final : google::protobuf::Closure
    {
        std::shared_ptr<Impl> impl;
        std::shared_ptr<ChannelEntry> entry;
        WorkerDispatchTarget target;
        brpc::Controller controller;
        dcp::worker::v2::WorkerCalculateResponse response;
        execution_contract::ExecutionDone done;
        ExecutionOutcome Result()
        {
            if (controller.Failed()) {
                // 超时与连接级失败分流：brpc 的 RPC 超时是内部码 ERPCTIMEDOUT（非 errno ETIMEDOUT），
                // 超时可能是慢负载而非实例死亡，逐出决策交给调用方
                if (controller.ErrorCode() == static_cast<int>(brpc::ERPCTIMEDOUT)) {
                    std::string errMsg =
                        "RPC 超时（" + std::to_string(impl->m_options.timeoutMs) + "ms）: endpoint=" + target.endpoint;
                    return ExecutionOutcome::Failed(ExecutionCode::kTimeout, std::move(errMsg));
                }
                switch (controller.ErrorCode()) {
                    case brpc::ELIMIT:
                    case brpc::EOVERCROWDED:
                        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable,
                                                        "远端暂时不可用：" + controller.ErrorText());
                    case ECONNREFUSED:
                    case ECONNRESET:
                    case ECONNABORTED:
                    case ENOTCONN:
                    case EPIPE:
                    case brpc::EFAILEDSOCKET:
                    case brpc::EEOF:
                    case brpc::ECLOSE:
                        break;
                    default:
                        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable,
                                                        "RPC 请求失败：" + controller.ErrorText());
                }
                WorkerClient::RemoveChannel(impl, target, entry);
                return ExecutionOutcome::Failed(ExecutionCode::kTransportFailure,
                                                "Worker v2 Calculate RPC 失败：" + controller.ErrorText());
            }
            ExecutionOutcome outcome = FromResponse(response);
            if (outcome.Code() == ExecutionCode::kInstanceMismatch) {
                WorkerClient::RemoveChannel(impl, target, entry);
            }
            return outcome;
        }
        void Run() override
        {
            const std::unique_ptr<RpcCall> self(this);
            auto result = ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法读取 Worker 响应");
            try {
                result = Result();
            } catch (...) {
                ERRLOG("Worker 响应转换异常");
            }
            auto completion = std::move(done);
            try {
                completion(std::move(result));
            } catch (...) {
                ERRLOG("Worker 完成通知发生异常");
            }
        }
    };
    std::unique_ptr<RpcCall> call;
    dcp::worker::v2::WorkerCalculateRequest request;
    try {
        auto entry = GetChannel(target);
        if (!entry) {
            auto completion = std::move(done);
            completion(ExecutionOutcome::Failed(ExecutionCode::kTransportFailure, "无法连接选定的 Worker"));
            return;
        }
        call = std::make_unique<RpcCall>();
        call->impl = m_impl;
        call->entry = std::move(entry);
        call->target = std::move(target);
        request.set_expected_instance_id(call->target.workerInstanceId);
        request.set_route_key(command.target.Value());
        request.set_data(std::move(command.payloadJson));
        call->controller.set_timeout_ms(m_impl->m_options.timeoutMs);
        call->controller.set_max_retry(0);
    } catch (const std::exception& error) {
        if (done) {
            done(ExecutionOutcome::Failed(ExecutionCode::kInternal,
                                          "无法发起 Worker 计算：" + std::string(error.what())));
        }
        return;
    }
    const auto entry = call->entry;
    dcp::worker::v2::WorkerExecutionV2Service_Stub stub(entry->channel.get());
    call->done = std::move(done);
    auto* rpc = call.release();
    stub.Calculate(&rpc->controller, &request, &rpc->response, rpc);
}

void WorkerClient::RemoveChannel(const std::shared_ptr<Impl>& impl, const WorkerDispatchTarget& target,
                                 const std::shared_ptr<ChannelEntry>& entry)
{
    std::lock_guard<bthread::Mutex> lock(impl->m_mutex);
    const auto existingChannel = impl->m_channels.find({target.endpoint, target.workerInstanceId});
    if (existingChannel != impl->m_channels.end() && existingChannel->second == entry) {
        impl->m_channels.erase(existingChannel);
    }
}

bool WorkerClient::RemoveChannel(const WorkerDispatchTarget& target)
{
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    return m_impl->m_channels.erase({target.endpoint, target.workerInstanceId}) != 0;
}

std::size_t WorkerClient::ChannelCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    return m_impl->m_channels.size();
}

}  // namespace dcp

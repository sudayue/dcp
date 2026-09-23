/**
 * @file WorkerClient.cpp
 * @brief Master 到 Worker v2 同步计算客户端实现
 */

#include "WorkerClient.h"

#include <algorithm>
#include <map>
#include <cerrno>
#include <memory>
#include <mutex>

#include <brpc/controller.h>
#include <brpc/errno.pb.h>
#include <bthread/mutex.h>
#include <brpc/channel.h>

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

WorkerClient::WorkerClient(WorkerClientOptions options) : m_impl(std::make_unique<Impl>(options))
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

ExecutionOutcome WorkerClient::Calculate(const WorkerDispatchTarget& target,
                                         const execution_contract::ExecutionCommand& command)
{
    const auto entry = GetChannel(target);
    if (!entry) {
        return ExecutionOutcome::Failed(ExecutionCode::kTransportFailure, "无法连接选定的 Worker");
    }

    dcp::worker::v2::WorkerExecutionV2Service_Stub stub(entry->channel.get());
    dcp::worker::v2::WorkerCalculateRequest request;
    request.set_expected_instance_id(target.workerInstanceId);
    request.set_route_key(command.target.Value());
    request.set_data(command.payloadJson);
    dcp::worker::v2::WorkerCalculateResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(m_impl->m_options.timeoutMs);
    controller.set_max_retry(0);
    stub.Calculate(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        // 超时与连接级失败分流：brpc 的 RPC 超时是内部码 ERPCTIMEDOUT（非 errno ETIMEDOUT），
        // 超时可能是慢负载而非实例死亡，逐出决策交给调用方
        if (controller.ErrorCode() == static_cast<int>(brpc::ERPCTIMEDOUT)) {
            std::string errMsg =
                "RPC 超时（" + std::to_string(m_impl->m_options.timeoutMs) + "ms）: endpoint=" + target.endpoint;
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
                return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "RPC 请求失败：" + controller.ErrorText());
        }
        RemoveChannel(target, entry);
        return ExecutionOutcome::Failed(ExecutionCode::kTransportFailure,
                                        "Worker v2 Calculate RPC 失败：" + controller.ErrorText());
    }
    ExecutionOutcome outcome = FromResponse(response);
    if (outcome.Code() == ExecutionCode::kInstanceMismatch) {
        RemoveChannel(target, entry);
    }
    return outcome;
}

void WorkerClient::RemoveChannel(const WorkerDispatchTarget& target, const std::shared_ptr<ChannelEntry>& entry)
{
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    const auto existingChannel = m_impl->m_channels.find({target.endpoint, target.workerInstanceId});
    if (existingChannel != m_impl->m_channels.end() && existingChannel->second == entry) {
        m_impl->m_channels.erase(existingChannel);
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

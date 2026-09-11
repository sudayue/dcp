/**
 * @file WorkerClient.cpp
 * @brief Master 到 Worker v2 同步计算客户端实现
 */

#include "WorkerClient.h"

#include <algorithm>
#include <cerrno>
#include <memory>
#include <mutex>

#include <brpc/controller.h>
#include <brpc/errno.pb.h>

#include "Log/Log.h"
#include "worker_execution_v2.pb.h"

namespace dcp {

WorkerClient::WorkerClient(WorkerClientOptions options) : m_options(options)
{
    m_options.connectTimeoutMs = std::max(1, m_options.connectTimeoutMs);
    m_options.timeoutMs = std::max(1, m_options.timeoutMs);
}

std::shared_ptr<WorkerClient::ChannelEntry> WorkerClient::GetChannel(const WorkerDispatchTarget& target)
{
    if (target.endpoint.empty()) {
        return nullptr;
    }
    const ChannelKey key{target.endpoint, target.workerInstanceId};
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto existingChannel = m_channels.find(key);
        if (existingChannel != m_channels.end()) {
            return existingChannel->second;
        }
    }

    auto entry = std::make_shared<ChannelEntry>();
    brpc::ChannelOptions options;
    options.connection_type = brpc::CONNECTION_TYPE_POOLED;
    options.connect_timeout_ms = m_options.connectTimeoutMs;
    options.timeout_ms = m_options.timeoutMs;
    options.max_retry = 0;
    if (entry->channel.Init(target.endpoint.c_str(), &options) != 0) {
        ERRLOG("无法初始化 Worker v2 Channel: endpoint=%s", target.endpoint.c_str());
        return nullptr;
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_channels.emplace(key, std::move(entry)).first->second;
}

CalculateResult WorkerClient::Calculate(const WorkerDispatchTarget& target, const CalculateCommand& command)
{
    const auto entry = GetChannel(target);
    if (!entry) {
        return {WorkerCallStatus::kTransportFailure, {}, "无法连接选定的 Worker"};
    }

    dcp::worker::v2::WorkerExecutionV2Service_Stub stub(&entry->channel);
    dcp::worker::v2::WorkerCalculateRequest request;
    request.set_expected_instance_id(target.workerInstanceId);
    request.set_route_key(command.routeKey);
    request.set_data(command.payloadJson);
    dcp::worker::v2::WorkerCalculateResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.timeoutMs);
    controller.set_max_retry(0);
    stub.Calculate(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        // 超时与连接级失败分流：brpc 的 RPC 超时是内部码 ERPCTIMEDOUT（非 errno ETIMEDOUT），
        // 超时可能是慢负载而非实例死亡，逐出决策交给调用方
        if (controller.ErrorCode() == static_cast<int>(brpc::ERPCTIMEDOUT)) {
            std::string errMsg =
                "RPC 超时（" + std::to_string(m_options.timeoutMs) + "ms）: endpoint=" + target.endpoint;
            return {WorkerCallStatus::kTimeout, {}, errMsg};
        }
        switch (controller.ErrorCode()) {
            case brpc::ELIMIT:
            case brpc::EOVERCROWDED:
                return {WorkerCallStatus::kUnavailable, {}, "远端暂时不可用：" + controller.ErrorText()};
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
                return {WorkerCallStatus::kRejected, {}, "RPC 请求失败：" + controller.ErrorText()};
        }
        RemoveChannel(target, entry);
        return {WorkerCallStatus::kTransportFailure, {}, "Worker v2 Calculate RPC 失败：" + controller.ErrorText()};
    }
    if (response.error_code() == dcp::worker::v2::WorkerCalculateResponse::INSTANCE_MISMATCH) {
        RemoveChannel(target, entry);
        return {WorkerCallStatus::kInstanceMismatch, {}, "Worker 执行实例失配"};
    }
    // C09.1-05：Controller OK + success=false = 计算失败；message 仅作诊断
    if (!response.success()) {
        return {WorkerCallStatus::kRejected, {}, response.message()};
    }
    return {WorkerCallStatus::kOk, response.data(), response.message()};
}

void WorkerClient::RemoveChannel(const WorkerDispatchTarget& target, const std::shared_ptr<ChannelEntry>& entry)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto existingChannel = m_channels.find({target.endpoint, target.workerInstanceId});
    if (existingChannel != m_channels.end() && existingChannel->second == entry) {
        m_channels.erase(existingChannel);
    }
}

}  // namespace dcp

/**
 * @file WorkerClient.cpp
 * @brief Master 到 Worker v2 同步计算客户端实现
 */

#include "WorkerClient.h"

#include <algorithm>
#include <memory>
#include <mutex>

#include <brpc/controller.h>

#include "Log/Log.h"
#include "worker_execution_v2.pb.h"

namespace dcp {

WorkerClient::WorkerClient(WorkerClientOptions options) : m_options(options)
{
    m_options.connectTimeoutMs = std::max(1, m_options.connectTimeoutMs);
    m_options.timeoutMs = std::max(1, m_options.timeoutMs);
}

brpc::Channel* WorkerClient::GetChannel(const std::string& endpoint)
{
    if (endpoint.empty()) {
        return nullptr;
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto existingChannel = m_channels.find(endpoint);
    if (existingChannel != m_channels.end()) {
        return existingChannel->second.get();
    }

    auto channel = std::make_unique<brpc::Channel>();
    brpc::ChannelOptions options;
    options.connection_type = brpc::CONNECTION_TYPE_POOLED;
    options.connect_timeout_ms = m_options.connectTimeoutMs;
    options.timeout_ms = m_options.timeoutMs;
    options.max_retry = 0;
    if (channel->Init(endpoint.c_str(), &options) != 0) {
        ERRLOG("无法初始化 Worker v2 Channel: endpoint=%s", endpoint.c_str());
        return nullptr;
    }

    brpc::Channel* result = channel.get();
    m_channels.emplace(endpoint, std::move(channel));
    return result;
}

CalculateResult WorkerClient::Calculate(const WorkerDispatchTarget& target, const CalculateCommand& command)
{
    brpc::Channel* channel = GetChannel(target.endpoint);
    if (channel == nullptr) {
        return {WorkerCallStatus::kTransportFailure, {}, "无法连接选定的 Worker"};
    }

    dcp::worker::v2::WorkerExecutionV2Service_Stub stub(channel);
    dcp::worker::v2::WorkerCalculateRequest request;
    request.set_route_key(command.routeKey);
    request.set_data(command.payloadJson);
    dcp::worker::v2::WorkerCalculateResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.timeoutMs);
    controller.set_max_retry(0);
    stub.Calculate(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {WorkerCallStatus::kTransportFailure, {}, "Worker v2 Calculate RPC 失败：" + controller.ErrorText()};
    }
    if (!response.success()) {
        const WorkerCallStatus status = response.message() == "worker capacity exceeded"
                                            ? WorkerCallStatus::kCapacityExhausted
                                            : WorkerCallStatus::kRejected;
        return {status, {}, response.message()};
    }
    return {WorkerCallStatus::kOk, response.data(), response.message()};
}

}  // namespace dcp

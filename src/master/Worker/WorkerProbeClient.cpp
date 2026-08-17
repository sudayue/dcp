/**
 * @file WorkerProbeClient.cpp
 * @brief Master 反向探测 Worker v2 执行服务客户端实现
 */

#include "WorkerProbeClient.h"

#include <algorithm>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "worker_execution_v2.pb.h"

namespace dcp {

WorkerProbeClient::WorkerProbeClient(WorkerProbeClientOptions options) : m_options(options)
{
    m_options.connectTimeoutMs = std::max(1, m_options.connectTimeoutMs);
    m_options.timeoutMs = std::max(1, m_options.timeoutMs);
}

WorkerProbeResult WorkerProbeClient::Probe(const std::string& endpoint) const
{
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = "baidu_std";
    channelOptions.connect_timeout_ms = m_options.connectTimeoutMs;
    channelOptions.timeout_ms = m_options.timeoutMs;
    channelOptions.max_retry = 0;

    brpc::Channel channel;
    if (channel.Init(endpoint.c_str(), &channelOptions) != 0) {
        return {false, {}, 0, "Worker Probe Channel 初始化失败"};
    }

    dcp::worker::v2::WorkerExecutionV2Service_Stub stub(&channel);
    dcp::worker::v2::WorkerProbeRequest request;
    dcp::worker::v2::WorkerProbeResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.timeoutMs);
    controller.set_max_retry(0);
    stub.WorkerProbe(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {false, {}, 0, "Worker Probe RPC 失败：" + controller.ErrorText()};
    }
    return {true, response.instance_id(), response.capacity(), {}};
}

}  // namespace dcp

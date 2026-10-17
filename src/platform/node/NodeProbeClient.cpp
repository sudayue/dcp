/**
 * @file NodeProbeClient.cpp
 * @brief 控制反向探测节点 v12 执行服务客户端实现
 */

#include "NodeProbeClient.h"

#include <algorithm>
#include <exception>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"
#include "node_execution_v12.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {

NodeProbeClient::NodeProbeClient(NodeProbeClientOptions options)
    : m_options(options)
{
    m_options.connectTimeout = std::max(1, m_options.connectTimeout);
    m_options.timeout = std::max(1, m_options.timeout);
}

NodeProbeResult NodeProbeClient::Probe(const std::string& endpoint) const
{
    try {
        net::RequireFixed("Worker endpoint", endpoint);
    } catch (const std::exception& error) {
        return {false, {}, 0, error.what()};
    }
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.connect_timeout_ms = m_options.connectTimeout;
    options.timeout_ms = m_options.timeout;
    options.max_retry = 0;
    brpc::Channel channel;
    if (channel.Init(endpoint.c_str(), &options) != 0) {
        return {false, {}, 0, "Worker Probe 通道初始化失败"};
    }
    node::v12::NodeExecutionService_Stub stub(&channel);
    node::v12::WorkerProbeRequest request;

    node::v12::WorkerProbeResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.timeout);
    controller.set_max_retry(0);
    stub.WorkerProbe(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {false, {}, 0, "Worker Probe RPC 失败：" + controller.ErrorText()};
    }
    if (!IsValidUuid(response.instance_id()) || response.capacity() == 0 || response.compute_capacity() == 0) {
        return {false, {}, 0, "Worker Probe 响应版本、实例或容量无效"};
    }
    return {true, response.instance_id(), response.capacity(), {}, response.compute_capacity()};
}

}  // namespace dcp

/**
 * @file NodeProbeClient.cpp
 * @brief 控制反向探测节点 v4 执行服务客户端实现
 */

#include "NodeProbeClient.h"

#include <algorithm>
#include <exception>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"
#include "infra/protocol/ExecutionV4Codec.h"
#include "node_execution_v4.pb.h"

namespace dcp {

NodeProbeClient::NodeProbeClient(NodeProbeClientOptions options)
    : m_options(options)
{
    m_options.connectTimeoutMs = std::max(1, m_options.connectTimeoutMs);
    m_options.timeoutMs = std::max(1, m_options.timeoutMs);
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
    options.connect_timeout_ms = m_options.connectTimeoutMs;
    options.timeout_ms = m_options.timeoutMs;
    options.max_retry = 0;
    brpc::Channel channel;
    if (channel.Init(endpoint.c_str(), &options) != 0) {
        return {false, {}, 0, "Worker Probe 通道初始化失败"};
    }
    node::v4::NodeExecutionService_Stub stub(&channel);
    node::v4::WorkerProbeRequest request;
    request.set_protocol_version(protocol::v4::kExecutionProtocolVersion);
    node::v4::WorkerProbeResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.timeoutMs);
    controller.set_max_retry(0);
    stub.WorkerProbe(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {false, {}, 0, "Worker Probe RPC 失败：" + controller.ErrorText()};
    }
    if (response.protocol_version() != protocol::v4::kExecutionProtocolVersion ||
        !IsValidUuid(response.instance_id()) || response.capacity() == 0) {
        return {false, {}, 0, "Worker Probe 响应版本、实例或容量无效"};
    }
    return {true, response.instance_id(), response.capacity(), {}};
}

}  // namespace dcp

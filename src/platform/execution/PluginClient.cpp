/**
 * @file PluginClient.cpp
 * @brief 节点到 Plugin v9 进程的探针客户端实现
 */

#include "PluginClient.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"
#include "plugin_runtime_v9.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
namespace {

constexpr char kBrpcProtocol[] = "baidu_std";

}  // namespace

void ValidatePluginProbeTimeout(std::chrono::milliseconds probeTimeout)
{
    if (probeTimeout.count() <= 0 || probeTimeout.count() > std::numeric_limits<int>::max()) {
        throw std::invalid_argument("platform.plugin_rpc.probe_timeout_ms 必须为 int 范围内的正毫秒值");
    }
}

PluginClient::PluginClient(std::chrono::milliseconds probeTimeout)
    : m_probeTimeout(probeTimeout)
{
    ValidatePluginProbeTimeout(m_probeTimeout);
}

PluginClient::~PluginClient() = default;

PluginProbeResult PluginClient::Probe(const std::string& endpoint)
{
    PluginProbeResult result;
    if (!net::IsValidAdvertisedEndpoint(endpoint)) {
        result.message = "插件探测要求有效的固定端点";
        return result;
    }
    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = static_cast<int>(m_probeTimeout.count());
    options.timeout_ms = options.connect_timeout_ms;
    options.max_retry = 0;
    if (channel.Init(endpoint.c_str(), &options) != 0) {
        result.message = "无法连接到插件端点：" + endpoint;
        return result;
    }
    dcp::plugin::v9::PluginRuntimeService_Stub stub(&channel);
    dcp::plugin::v9::ProbeRequest request;
    request.set_protocol_version(protocol::v9::kExecutionProtocolVersion);
    dcp::plugin::v9::ProbeResponse response;
    brpc::Controller controller;
    controller.set_max_retry(0);
    stub.Probe(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        result.message = "插件探测 RPC 失败：" + controller.ErrorText();
        return result;
    }
    result.transportSucceeded = true;
    if (response.stopping()) {
        result.message = "插件正在停止，Probe仍可查询资源事实但不再用于准入";
        return result;
    }
    if (response.protocol_version() != protocol::v9::kExecutionProtocolVersion || !response.has_plugin() ||
        !IsValidUuid(response.instance_id())) {
        result.message = "插件探测返回协议版本、实例或描述无效";
        return result;
    }
    auto advertisement = protocol::v9::ReadAdvertisement(response.plugin(), result.message);
    if (!advertisement) {
        return result;
    }
    const auto& name = response.instance_name();
    if (name.empty() || name.size() > 128 ||
        std::any_of(name.begin(), name.end(), [](unsigned char value) { return value < 32 || value == 127; })) {
        result.message = "插件探测返回实例展示名称无效";
        return result;
    }
    result.descriptor = std::move(advertisement->definition);
    result.policy = std::move(advertisement->capabilities);
    result.instanceId = response.instance_id();
    result.instanceName = name;
    return result;
}

}  // namespace dcp

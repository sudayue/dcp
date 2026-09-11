/**
 * @file PluginClient.cpp
 * @brief Worker 到 Plugin v2 进程的 RPC Client 实现
 */

#include "PluginClient.h"

#include <algorithm>
#include <cerrno>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/errno.pb.h>

#include "Log/Log.h"
#include "plugin_runtime_v2.pb.h"

namespace dcp {
namespace {

constexpr char kBrpcProtocol[] = "baidu_std";

}  // namespace

struct PluginClient::ChannelEntry
{
    brpc::Channel channel;
    std::unique_ptr<dcp::plugin::v2::PluginRuntimeV2Service_Stub> stub;
};

PluginClient::PluginClient(PluginClientOptions options) : m_options(std::move(options))
{
    m_options.connectTimeoutMs = std::max(1, m_options.connectTimeoutMs);
    m_options.rpcTimeoutMs = std::max(1, m_options.rpcTimeoutMs);
    m_options.probeTimeout = std::max(std::chrono::milliseconds(1), m_options.probeTimeout);
}

PluginClient::~PluginClient() = default;

PluginProbeResult PluginClient::Probe(const std::string& endpoint)
{
    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = static_cast<int>(m_options.probeTimeout.count());
    options.timeout_ms = static_cast<int>(m_options.probeTimeout.count());
    options.max_retry = 0;
    if (channel.Init(endpoint.c_str(), &options) != 0) {
        return {false, {}, {}, "无法连接到插件端点: " + endpoint};
    }

    dcp::plugin::v2::PluginRuntimeV2Service_Stub stub(&channel);
    dcp::plugin::v2::ProbeRequest request;
    dcp::plugin::v2::ProbeResponse response;
    brpc::Controller controller;
    controller.set_max_retry(0);
    controller.set_timeout_ms(static_cast<int>(m_options.probeTimeout.count()));
    stub.Probe(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {false, {}, {}, "Probe RPC 失败: " + controller.ErrorText()};
    }

    PluginProbeResult result;
    result.transportSucceeded = true;
    result.plugin.key.id = response.plugin().id();
    result.plugin.key.subtype = response.plugin().subtype();
    result.plugin.name = response.plugin().name();
    if (response.plugin().type() == dcp::common::v2::Plugin::MODEL) {
        result.plugin.key.type = PluginType::kModel;
    } else if (response.plugin().type() == dcp::common::v2::Plugin::HOST) {
        result.plugin.key.type = PluginType::kHost;
    } else {
        result.message = "Probe 返回的 Plugin type 无效";
        return result;
    }
    result.instanceId = response.instance_id();
    if (!IsValidPluginKey(result.plugin.key) || result.plugin.name.empty() || result.instanceId.empty()) {
        result.message = "Probe 返回的 Plugin 身份字段非法";
    }
    return result;
}

PluginCalculationResult PluginClient::Calculate(const worker::PluginTarget& target, std::string_view payloadJson)
{
    const auto channel = GetOrCreateChannel(target);
    if (!channel) {
        return {PluginRpcStatus::kTransportFailure, {}, "无法连接到插件端点: " + target.rpcEndpoint};
    }
    dcp::plugin::v2::PluginCalculateRequest request;
    request.set_data(std::string(payloadJson));
    request.set_expected_instance_id(target.instanceId);
    dcp::plugin::v2::PluginCalculateResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.rpcTimeoutMs);
    controller.set_max_retry(0);
    channel->stub->Calculate(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        // 超时与连接级失败分流：超时可能是插件慢负载而非实例死亡，摘除决策交给调用方
        if (controller.ErrorCode() == static_cast<int>(brpc::ERPCTIMEDOUT)) {
            return {PluginRpcStatus::kTimeout,
                    {},
                    "Plugin Calculate 超时（" + std::to_string(m_options.rpcTimeoutMs) +
                        "ms）: endpoint=" + target.rpcEndpoint};
        }
        switch (controller.ErrorCode()) {
            case brpc::ELIMIT:
            case brpc::EOVERCROWDED:
                return {PluginRpcStatus::kUnavailable, {}, "远端暂时不可用：" + controller.ErrorText()};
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
                return {PluginRpcStatus::kRejected, {}, "RPC 请求失败：" + controller.ErrorText()};
        }
        RemoveChannel(target, channel);
        return {PluginRpcStatus::kTransportFailure, {}, controller.ErrorText()};
    }
    if (response.error_code() == dcp::plugin::v2::PluginCalculateResponse::INSTANCE_MISMATCH) {
        RemoveChannel(target, channel);
        return {PluginRpcStatus::kInstanceMismatch, {}, "Plugin 执行实例失配"};
    }
    if (!response.success()) {
        return {PluginRpcStatus::kRejected, {}, response.message()};
    }
    return {PluginRpcStatus::kSucceeded, response.data(), {}};
}

bool PluginClient::RemoveChannel(const worker::PluginTarget& target)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_channels.erase({target.rpcEndpoint, target.instanceId}) != 0;
}

void PluginClient::RemoveChannel(const worker::PluginTarget& target, const std::shared_ptr<ChannelEntry>& entry)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto existing = m_channels.find({target.rpcEndpoint, target.instanceId});
    if (existing != m_channels.end() && existing->second == entry) {
        m_channels.erase(existing);
    }
}

void PluginClient::ClearChannels()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_channels.clear();
}

std::shared_ptr<PluginClient::ChannelEntry> PluginClient::GetOrCreateChannel(const worker::PluginTarget& target)
{
    const auto key = std::make_pair(target.rpcEndpoint, target.instanceId);
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto existing = m_channels.find(key);
        if (existing != m_channels.end()) {
            return existing->second;
        }
    }
    auto entry = std::make_shared<ChannelEntry>();
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = m_options.connectTimeoutMs;
    options.timeout_ms = m_options.rpcTimeoutMs;
    options.max_retry = 0;
    if (entry->channel.Init(target.rpcEndpoint.c_str(), &options) != 0) {
        ERRLOG("PluginClient 无法初始化 Channel: endpoint=%s", target.rpcEndpoint.c_str());
        return nullptr;
    }
    entry->stub = std::make_unique<dcp::plugin::v2::PluginRuntimeV2Service_Stub>(&entry->channel);
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_channels.emplace(key, entry).first->second;
}

}  // namespace dcp


#include "NodeControlClient.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "NodeSession.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "infra/net/Endpoint.h"
#include "node_control_v6.pb.h"
#include "transport/ExecutionV6Codec.h"

namespace dcp {
void ValidateNodeControlClientOptions(const NodeControlClientOptions& options)
{
    if (options.rpcTimeoutMs <= 0 || options.connectTimeoutMs <= 0) {
        throw std::invalid_argument("节点控制通信期限必须大于零");
    }
}

struct NodeControlClient::Impl
{
    explicit Impl(NodeControlClientOptions value)
        : options(std::move(value))
    {
        ValidateNodeControlClientOptions(options);
    }

    bool InitChannel()
    {
        if (stub) {
            return true;
        }
        net::RequireFixed("控制节点endpoint", options.controlEndpoint);
        brpc::ChannelOptions channelOptions;
        channelOptions.protocol = "baidu_std";
        channelOptions.timeout_ms = options.rpcTimeoutMs;
        channelOptions.connect_timeout_ms = options.connectTimeoutMs;
        channelOptions.max_retry = 0;
        if (channel.Init(options.controlEndpoint.c_str(), &channelOptions) != 0) {
            return false;
        }
        stub = std::make_unique<node::v6::NodeControlService_Stub>(&channel);
        return true;
    }

    std::optional<std::string> Register(const NodeSessionIdentity& identity, std::uint32_t capacity)
    {
        if (!InitChannel()) {
            return std::nullopt;
        }
        node::v6::RegisterWorkerRequest request;
        request.set_protocol_version(protocol::v6::kExecutionProtocolVersion);
        request.set_endpoint(identity.endpoint);
        request.set_instance_id(identity.instanceId);
        request.set_capacity(capacity);
        node::v6::RegisterWorkerResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(options.rpcTimeoutMs);
        controller.set_max_retry(0);
        stub->RegisterWorker(&controller, &request, &response, nullptr);
        if (controller.Failed() || response.protocol_version() != protocol::v6::kExecutionProtocolVersion ||
            !response.success()) {
            WARNLOG("节点登记RPC失败：%s", response.message().c_str());
            return std::nullopt;
        }
        return response.control_instance_id();
    }

    bool Heartbeat(const NodeSessionIdentity& identity)
    {
        node::v6::WorkerHeartbeatRequest request;
        request.set_protocol_version(protocol::v6::kExecutionProtocolVersion);
        request.set_endpoint(identity.endpoint);
        request.set_instance_id(identity.instanceId);
        node::v6::WorkerHeartbeatResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(options.rpcTimeoutMs);
        controller.set_max_retry(0);
        stub->WorkerHeartbeat(&controller, &request, &response, nullptr);
        return !controller.Failed() && response.protocol_version() == protocol::v6::kExecutionProtocolVersion &&
               response.registered();
    }

    bool Report(const NodePluginReport& report)
    {
        node::v6::ReportPluginsRequest request;
        request.set_protocol_version(protocol::v6::kExecutionProtocolVersion);
        request.set_endpoint(report.session.endpoint);
        request.set_instance_id(report.session.instanceId);
        request.set_report_sequence(report.reportSequence);
        for (const auto& instance : report.instances) {
            protocol::v6::WriteInstanceAdvertisement(instance, request.add_plugins());
        }
        node::v6::ReportPluginsResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(options.rpcTimeoutMs);
        controller.set_max_retry(0);
        stub->ReportPlugins(&controller, &request, &response, nullptr);
        return !controller.Failed() && response.protocol_version() == protocol::v6::kExecutionProtocolVersion &&
               response.success();
    }

    NodeControlClientOptions options;
    brpc::Channel channel;
    std::unique_ptr<node::v6::NodeControlService_Stub> stub;
};

NodeControlClient::NodeControlClient(NodeControlClientOptions options)
    : m_impl(std::make_shared<Impl>(std::move(options)))
{
}
NodeControlClient::~NodeControlClient() = default;
NodeSessionPorts NodeControlClient::Ports() const
{
    NodeSessionPorts ports;
    ports.registerNode = [owner = m_impl](const NodeSessionIdentity& identity, std::uint32_t capacity) {
        return owner->Register(identity, capacity);
    };
    ports.heartbeat = [owner = m_impl](const NodeSessionIdentity& identity) { return owner->Heartbeat(identity); };
    ports.report = [owner = m_impl](const NodePluginReport& report) { return owner->Report(report); };
    return ports;
}
}  // namespace dcp

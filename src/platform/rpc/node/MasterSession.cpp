#include "MasterSession.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "Net/Endpoint.h"
#include "common/Protocol/ExecutionV4Codec.h"
#include "node_control_v4.pb.h"
#include "runtime/node/NodeSession.h"

namespace dcp {
void ValidateMasterSessionPolicy(const MasterSessionPolicy& policy)
{
    if (policy.heartbeatInterval.count() <= 0 || policy.rpcTimeoutMs <= 0) {
        throw std::invalid_argument("节点控制会话心跳与RPC期限必须大于零");
    }
}

struct MasterSession::Impl
{
    explicit Impl(MasterSessionOptions value)
        : options(std::move(value))
    {
        if (options.maxConcurrency <= 0) {
            throw std::invalid_argument("节点控制会话容量必须大于零");
        }
        ValidateMasterSessionPolicy(options.policy);
        NodeSessionOptions sessionOptions;
        sessionOptions.session = {
            options.workerEndpoint, options.workerInstanceId.empty() ? GenerateUuidV4() : options.workerInstanceId
        };
        sessionOptions.capacity = static_cast<std::uint32_t>(options.maxConcurrency);
        sessionOptions.heartbeatInterval = options.policy.heartbeatInterval;
        NodeSessionPorts ports;
        ports.registerNode = [this](const WorkerSession& identity, std::uint32_t capacity) {
            return Register(identity, capacity);
        };
        ports.heartbeat = [this](const WorkerSession& identity) { return Heartbeat(identity); };
        ports.report = [this](const WorkerPluginReport& report) { return Report(report); };
        session = std::make_unique<NodeSession>(std::move(sessionOptions), std::move(ports));
    }

    bool InitChannel()
    {
        if (stub) {
            return true;
        }
        net::RequireFixed("控制节点endpoint", options.masterAddress);
        net::RequireFixed("执行节点endpoint", options.workerEndpoint);
        brpc::ChannelOptions channelOptions;
        channelOptions.protocol = "baidu_std";
        channelOptions.timeout_ms = options.policy.rpcTimeoutMs;
        channelOptions.connect_timeout_ms = 1000;
        channelOptions.max_retry = 0;
        if (channel.Init(options.masterAddress.c_str(), &channelOptions) != 0) {
            return false;
        }
        stub = std::make_unique<node::v4::NodeControlService_Stub>(&channel);
        return true;
    }

    std::optional<std::string> Register(const WorkerSession& identity, std::uint32_t capacity)
    {
        if (!InitChannel()) {
            return std::nullopt;
        }
        node::v4::RegisterWorkerRequest request;
        request.set_protocol_version(protocol::v4::kExecutionProtocolVersion);
        request.set_endpoint(identity.endpoint);
        request.set_instance_id(identity.instanceId);
        request.set_capacity(capacity);
        node::v4::RegisterWorkerResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(options.policy.rpcTimeoutMs);
        controller.set_max_retry(0);
        stub->RegisterWorker(&controller, &request, &response, nullptr);
        if (controller.Failed() || response.protocol_version() != protocol::v4::kExecutionProtocolVersion ||
            !response.success()) {
            WARNLOG("节点登记RPC失败：%s", response.message().c_str());
            return std::nullopt;
        }
        return response.control_instance_id();
    }

    bool Heartbeat(const WorkerSession& identity)
    {
        node::v4::WorkerHeartbeatRequest request;
        request.set_protocol_version(protocol::v4::kExecutionProtocolVersion);
        request.set_endpoint(identity.endpoint);
        request.set_instance_id(identity.instanceId);
        node::v4::WorkerHeartbeatResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(options.policy.rpcTimeoutMs);
        controller.set_max_retry(0);
        stub->WorkerHeartbeat(&controller, &request, &response, nullptr);
        return !controller.Failed() && response.protocol_version() == protocol::v4::kExecutionProtocolVersion &&
               response.registered();
    }

    bool Report(const WorkerPluginReport& report)
    {
        node::v4::ReportPluginsRequest request;
        request.set_protocol_version(protocol::v4::kExecutionProtocolVersion);
        request.set_endpoint(report.session.endpoint);
        request.set_instance_id(report.session.instanceId);
        request.set_report_sequence(report.reportSequence);
        for (const auto& instance : report.instances) {
            protocol::v4::WriteInstanceAdvertisement(instance, request.add_plugins());
        }
        node::v4::ReportPluginsResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(options.policy.rpcTimeoutMs);
        controller.set_max_retry(0);
        stub->ReportPlugins(&controller, &request, &response, nullptr);
        return !controller.Failed() && response.protocol_version() == protocol::v4::kExecutionProtocolVersion &&
               response.success();
    }

    MasterSessionOptions options;
    brpc::Channel channel;
    std::unique_ptr<node::v4::NodeControlService_Stub> stub;
    std::unique_ptr<NodeSession> session;
};

MasterSession::MasterSession(MasterSessionOptions options)
    : m_impl(std::make_unique<Impl>(std::move(options)))
{
}
MasterSession::~MasterSession() = default;
bool MasterSession::Start(PluginService& plugins)
{
    return m_impl->session->Start(plugins);
}
void MasterSession::Stop()
{
    m_impl->session->Stop();
}
const std::string& MasterSession::InstanceId() const noexcept
{
    return m_impl->session->InstanceId();
}
void MasterSession::NotifyPluginsChanged()
{
    m_impl->session->NotifyPluginsChanged();
}
std::string MasterSession::ControlInstanceId() const
{
    return m_impl->session->ControlInstanceId();
}
}  // namespace dcp

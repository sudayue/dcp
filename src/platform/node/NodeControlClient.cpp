
#include "NodeControlClient.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "NodeReportLimits.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "infra/net/Endpoint.h"
#include "node_control_v13.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
void ValidateNodeControlClientOptions(const NodeControlClientOptions& options)
{
    if (options.rpcTimeout <= 0 || options.connectTimeout <= 0) {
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
        // Controller 继承通道的单次期限和禁重试策略；报告块仅按整份剩余期限收紧超时。
        channelOptions.timeout_ms = options.rpcTimeout;
        channelOptions.connect_timeout_ms = options.connectTimeout;
        channelOptions.max_retry = 0;
        if (channel.Init(options.controlEndpoint.c_str(), &channelOptions) != 0) {
            return false;
        }
        stub = std::make_unique<node::v13::NodeControlService_Stub>(&channel);
        return true;
    }

    std::optional<std::string> Register(const NodeSessionIdentity& identity, std::uint32_t capacity)
    {
        if (!InitChannel()) {
            return std::nullopt;
        }
        node::v13::RegisterWorkerRequest request;

        request.set_endpoint(identity.endpoint);
        request.set_instance_id(identity.instanceId);
        request.set_capacity(capacity);
        node::v13::RegisterWorkerResponse response;
        brpc::Controller controller;
        stub->RegisterWorker(&controller, &request, &response, nullptr);
        if (controller.Failed() || !response.success()) {
            WARNLOG("节点登记RPC失败：%s", response.message().c_str());
            return std::nullopt;
        }
        return response.control_instance_id();
    }

    bool Heartbeat(const NodeSessionIdentity& identity)
    {
        node::v13::WorkerHeartbeatRequest request;

        request.set_endpoint(identity.endpoint);
        request.set_instance_id(identity.instanceId);
        node::v13::WorkerHeartbeatResponse response;
        brpc::Controller controller;
        stub->WorkerHeartbeat(&controller, &request, &response, nullptr);
        return !controller.Failed() && response.registered();
    }

    bool Report(const NodePluginReport& report)
    {
        using Clock = std::chrono::steady_clock;
        const auto deadline = Clock::now() + std::chrono::milliseconds(options.rpcTimeout);
        if (!stub || report.reportSequence == 0 || report.instances.size() > kMaxReportedPluginInstances) {
            return false;
        }
        std::size_t offset = 0;
        do {
            node::v13::ReportPluginsChunkRequest request;
            request.set_endpoint(report.session.endpoint);
            request.set_instance_id(report.session.instanceId);
            request.set_report_sequence(report.reportSequence);
            request.set_total_plugins(static_cast<std::uint32_t>(report.instances.size()));
            request.set_offset(static_cast<std::uint32_t>(offset));
            while (offset + static_cast<std::size_t>(request.plugins_size()) < report.instances.size()) {
                if (Clock::now() >= deadline) {
                    return false;
                }
                const auto index = offset + static_cast<std::size_t>(request.plugins_size());
                protocol::v13::WriteInstanceAdvertisement(report.instances[index], request.add_plugins());
                request.set_finish(index + 1 == report.instances.size());
                if (request.ByteSizeLong() > kNodeReportChunkBytes) {
                    request.mutable_plugins()->RemoveLast();
                    request.set_finish(false);
                    if (request.plugins().empty()) {
                        WARNLOG("单个插件描述超过报告块上限");
                        return false;
                    }
                    break;
                }
            }
            const auto next = offset + static_cast<std::size_t>(request.plugins_size());
            request.set_finish(next == report.instances.size());
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
            if (remaining.count() <= 0 || request.ByteSizeLong() > kNodeReportChunkBytes) {
                return false;
            }
            node::v13::ReportPluginsChunkResponse response;
            brpc::Controller controller;
            controller.set_timeout_ms(static_cast<int>(remaining.count()));
            stub->ReportPluginsChunk(&controller, &request, &response, nullptr);
            if (controller.Failed() || !response.success() || response.committed() != request.finish() ||
                Clock::now() >= deadline) {
                return false;
            }
            offset = next;
        } while (offset < report.instances.size());
        return true;
    }

    NodeControlClientOptions options;
    brpc::Channel channel;
    std::unique_ptr<node::v13::NodeControlService_Stub> stub;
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

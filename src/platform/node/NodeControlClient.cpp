
#include "NodeControlClient.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <google/protobuf/wire_format_lite.h>

#include "NodeReportLimits.h"
#include "dcp/ProtocolVersion.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "infra/memory/MemoryBudget.h"
#include "infra/net/Endpoint.h"
#include "node_control.pb.h"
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
        stub = std::make_unique<dcp::node::NodeControlService_Stub>(&channel);
        return true;
    }

    std::optional<std::string> Register(const NodeSessionIdentity& identity, std::uint32_t capacity)
    {
        if (!InitChannel()) {
            return std::nullopt;
        }
        dcp::node::RegisterWorkerRequest request;
        request.set_protocol_version(protocol::kRpcVersion);
        request.set_endpoint(identity.endpoint);
        request.set_instance_id(identity.instanceId);
        request.set_capacity(capacity);
        dcp::node::RegisterWorkerResponse response;
        brpc::Controller controller;
        stub->RegisterWorker(&controller, &request, &response, nullptr);
        if (controller.Failed() || !response.success()) {
            WARNLOG("节点登记RPC失败：%s", response.message().c_str());
            return std::nullopt;
        }
        if (response.protocol_version() != protocol::kRpcVersion) {
            WARNLOG("控制节点 RPC 协议版本不匹配");
            return std::nullopt;
        }
        return response.control_instance_id();
    }

    bool Heartbeat(const NodeSessionIdentity& identity)
    {
        dcp::node::WorkerHeartbeatRequest request;

        request.set_endpoint(identity.endpoint);
        request.set_instance_id(identity.instanceId);
        dcp::node::WorkerHeartbeatResponse response;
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
        memory::MemoryLease encodingMemory;
        if (options.memoryBudget) {
            // 包络覆盖当前块、待加入单项及 protobuf 字段、容器容量和字符串分配。
            auto acquired = options.memoryBudget->TryAcquire(kNodeReportChunkBytes * 8);
            if (!acquired) {
                return false;
            }
            encodingMemory = std::move(*acquired);
        }
        using WireFormat = google::protobuf::internal::WireFormatLite;
        using Chunk = dcp::node::ReportPluginsChunkRequest;
        const auto pluginTagBytes = WireFormat::TagSize(Chunk::kPluginsFieldNumber, WireFormat::TYPE_MESSAGE);
        const auto finishBytes =
            WireFormat::TagSize(Chunk::kFinishFieldNumber, WireFormat::TYPE_BOOL) + WireFormat::kBoolSize;
        dcp::common::PluginInstanceAdvertisement pending;
        std::optional<std::size_t> pendingSize;
        std::size_t offset = 0;
        do {
            dcp::node::ReportPluginsChunkRequest request;
            request.set_endpoint(report.session.endpoint);
            request.set_instance_id(report.session.instanceId);
            request.set_report_sequence(report.reportSequence);
            request.set_total_plugins(static_cast<std::uint32_t>(report.instances.size()));
            request.set_offset(static_cast<std::uint32_t>(offset));
            auto requestSize = request.ByteSizeLong();
            while (offset + static_cast<std::size_t>(request.plugins_size()) < report.instances.size()) {
                if (Clock::now() >= deadline) {
                    return false;
                }
                const auto index = offset + static_cast<std::size_t>(request.plugins_size());
                if (!pendingSize) {
                    protocol::WriteInstanceAdvertisement(report.instances[index], &pending);
                    pendingSize = pluginTagBytes + WireFormat::MessageSize(pending);
                }
                // 由 protobuf 计算单项 tag、长度前缀和正文；末项另计 finish，不重复扫描已加入前缀。
                const auto terminalSize = index + 1 == report.instances.size() ? finishBytes : 0;
                if (requestSize > kNodeReportChunkBytes || *pendingSize > kNodeReportChunkBytes - requestSize ||
                    terminalSize > kNodeReportChunkBytes - requestSize - *pendingSize) {
                    if (request.plugins().empty()) {
                        WARNLOG("单个插件描述超过报告块上限");
                        return false;
                    }
                    break;
                }
                request.add_plugins()->Swap(&pending);
                requestSize += *pendingSize;
                pendingSize.reset();
            }
            const auto next = offset + static_cast<std::size_t>(request.plugins_size());
            request.set_finish(next == report.instances.size());
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
            if (remaining.count() <= 0 || request.ByteSizeLong() > kNodeReportChunkBytes) {
                return false;
            }
            dcp::node::ReportPluginsChunkResponse response;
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
    std::unique_ptr<dcp::node::NodeControlService_Stub> stub;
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

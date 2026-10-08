/**
 * @file PluginClient.cpp
 * @brief 节点到 Plugin v4 进程的 RPC Client 实现
 */

#include "PluginClient.h"

#include <algorithm>
#include <cerrno>
#include <exception>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/errno.pb.h>
#include <bthread/mutex.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "Net/Endpoint.h"
#include "common/Protocol/ExecutionV4Codec.h"
#include "plugin_runtime_v4.pb.h"

namespace dcp {
struct PluginClient::Impl
{
    explicit Impl(PluginClientOptions options)
        : m_options(std::move(options))
    {
    }
    PluginClientOptions m_options;
    mutable bthread::Mutex m_mutex;
    std::map<std::pair<std::string, std::string>, std::shared_ptr<ChannelEntry>> m_channels;
};

namespace {

constexpr char kBrpcProtocol[] = "baidu_std";

using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

}  // namespace

struct PluginClient::ChannelEntry
{
    brpc::Channel channel;
    std::unique_ptr<dcp::plugin::v4::PluginRuntimeService_Stub> stub;
};

void ValidatePluginClientOptions(const PluginClientOptions& options)
{
    if (options.connectTimeoutMs <= 0) {
        throw std::invalid_argument("worker.plugin_rpc.connect_timeout_ms 必须大于零");
    }
    if (options.rpcTimeoutMs <= 0) {
        throw std::invalid_argument("worker.plugin_rpc.timeout_ms 必须大于零");
    }
    if (options.probeTimeout.count() <= 0 || options.probeTimeout.count() > std::numeric_limits<int>::max()) {
        throw std::invalid_argument("worker.plugin_rpc.probe_timeout_ms 必须为 int 范围内的正毫秒值");
    }
}

PluginClient::PluginClient(PluginClientOptions options)
    : m_impl(std::make_shared<Impl>(std::move(options)))
{
    ValidatePluginClientOptions(m_impl->m_options);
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
    options.connect_timeout_ms = static_cast<int>(m_impl->m_options.probeTimeout.count());
    options.timeout_ms = options.connect_timeout_ms;
    options.max_retry = 0;
    if (channel.Init(endpoint.c_str(), &options) != 0) {
        result.message = "无法连接到插件端点：" + endpoint;
        return result;
    }
    dcp::plugin::v4::PluginRuntimeService_Stub stub(&channel);
    dcp::plugin::v4::ProbeRequest request;
    request.set_protocol_version(protocol::v4::kExecutionProtocolVersion);
    dcp::plugin::v4::ProbeResponse response;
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
    if (response.protocol_version() != protocol::v4::kExecutionProtocolVersion || !response.has_plugin() ||
        !IsValidUuid(response.instance_id())) {
        result.message = "插件探测返回协议版本、实例或描述无效";
        return result;
    }
    auto advertisement = protocol::v4::ReadAdvertisement(response.plugin(), result.message);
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
    result.policy = PluginInstancePolicy{std::move(advertisement->enabledOperations), advertisement->maxLiveSessions};
    result.instanceId = response.instance_id();
    result.instanceName = name;
    return result;
}

void PluginClient::ExecuteAsync(
    worker::PluginTarget target, execution_contract::ExecutionInvocation invocation, worker::TimePoint deadline,
    execution_contract::ExecutionDone done
)
{
    if (!done) {
        throw std::invalid_argument("计算完成函数不得为空");
    }
    const auto deliver = [&done](ExecutionOutcome outcome) {
        auto completion = std::move(done);
        if (completion) {
            try {
                completion(std::move(outcome));
            } catch (...) {
                ERRLOG("插件完成通知发生异常");
            }
        }
    };
    struct Call
    {
        std::shared_ptr<Impl> impl;
        std::shared_ptr<ChannelEntry> channel;
        worker::PluginTarget target;
        execution::v4::ExecuteRequest request;
        execution::v4::ExecuteResponse response;
        brpc::Controller controller;
        PluginSelection selection;
        PayloadSchema outputSchema;
        std::size_t maxResultBytes = 0;
        execution_contract::ExecutionDone done;

        void RemoveChannel()
        {
            std::lock_guard<bthread::Mutex> lock(impl->m_mutex);
            const auto found = impl->m_channels.find({target.rpcEndpoint, target.instanceId});
            if (found != impl->m_channels.end() && found->second == channel) {
                impl->m_channels.erase(found);
            }
        }

        ExecutionOutcome Result()
        {
            if (controller.Failed()) {
                if (controller.ErrorCode() == static_cast<int>(brpc::ERPCTIMEDOUT)) {
                    return ExecutionOutcome::Failed(
                        ExecutionCode::kTimeout, "插件 RPC 超时：" + controller.ErrorText(), {}, std::nullopt, true
                    );
                }
                if (controller.ErrorCode() == brpc::EINTERNAL) {
                    return ExecutionOutcome::Failed(
                        ExecutionCode::kInternal, "RPC 服务内部错误", {}, std::nullopt, true
                    );
                }
                if (controller.ErrorCode() == brpc::EREQUEST) {
                    return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "RPC 服务拒绝请求");
                }
                if (controller.ErrorCode() == brpc::ELIMIT || controller.ErrorCode() == brpc::EOVERCROWDED) {
                    return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "插件 RPC 容量已满");
                }
                RemoveChannel();
                return ExecutionOutcome::Failed(
                    ExecutionCode::kTransportFailure, controller.ErrorText(), {}, std::nullopt, true
                );
            }
            auto outcome = protocol::v4::ReadOutcome(
                std::move(response), request.request_id(), selection, outputSchema, maxResultBytes
            );
            const auto& receipt = outcome.Receipt();
            if (outcome.IsSucceeded() && receipt && receipt->pluginInstanceId != target.instanceId) {
                outcome = ExecutionOutcome::Failed(
                    ExecutionCode::kInstanceMismatch, "实际插件回执的实例不匹配", {}, std::nullopt, true
                );
            }
            if (outcome.Code() == ExecutionCode::kInstanceMismatch) {
                RemoveChannel();
            }
            return outcome;
        }

        void Complete()
        {
            auto outcome =
                ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法处理插件响应", {}, std::nullopt, true);
            try {
                outcome = Result();
            } catch (const std::exception& error) {
                ERRLOG("插件响应转换异常：%s", error.what());
            } catch (...) {
                ERRLOG("插件响应转换发生未知异常");
            }
            auto completion = std::move(done);
            try {
                completion(std::move(outcome));
            } catch (...) {
                ERRLOG("插件完成通知发生异常");
            }
        }
    };
    struct Completion final : google::protobuf::Closure
    {
        explicit Completion(std::shared_ptr<Call> owner)
            : call(std::move(owner))
        {
        }
        void Run() override
        {
            const std::unique_ptr<Completion> self(this);
            call->Complete();
        }
        std::shared_ptr<Call> call;
    };

    std::shared_ptr<Call> call;
    std::unique_ptr<Completion> completion;
    try {
        const auto selection = execution_contract::MakePluginSelection(invocation);
        const auto* operation = FindPluginOperation(target.descriptor, invocation.request.operation);
        if (!MatchesPlugin(target.descriptor, selection) || !operation) {
            deliver(ExecutionOutcome::Rejected(ExecutionCode::kNotFound, "目标插件不支持本次精确发布与操作合同"));
            return;
        }
        if (!IsValidUuid(target.instanceId) ||
            invocation.request.input.ByteSize() > target.descriptor.limits.maxInputBytes ||
            invocation.maxResultBytes == 0 || invocation.maxResultBytes > target.descriptor.limits.maxResultBytes) {
            deliver(ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "插件请求实例、关联或字节预算无效"));
            return;
        }
        call = std::make_shared<Call>();
        call->impl = m_impl;
        call->channel = GetOrCreateChannel(target);
        if (!call->channel) {
            deliver(ExecutionOutcome::Rejected(ExecutionCode::kTransportFailure, "无法初始化插件通道"));
            return;
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - worker::TimePoint::clock::now());
        if (remaining.count() <= 0) {
            deliver(ExecutionOutcome::Rejected(ExecutionCode::kTimeout, "请求期限已到，尚未向插件发送"));
            return;
        }
        const auto budgetMs = std::min(remaining.count(), static_cast<std::int64_t>(m_impl->m_options.rpcTimeoutMs));
        invocation.remainingTimeoutMs = static_cast<std::uint64_t>(budgetMs);
        call->selection = selection;
        call->outputSchema = operation->output;
        call->target = std::move(target);
        call->maxResultBytes = invocation.maxResultBytes;
        protocol::v4::WriteInvocation(std::move(invocation), call->target.instanceId, &call->request);
        call->controller.set_timeout_ms(static_cast<int>(budgetMs));
        call->controller.set_max_retry(0);
        completion = std::make_unique<Completion>(call);
        call->done = std::move(done);
    } catch (const std::exception& error) {
        deliver(ExecutionOutcome::Rejected(ExecutionCode::kInternal, "无法发起插件计算：" + std::string(error.what())));
        return;
    }
    // 发起者与完成通知共享 Call，覆盖同步回调已经执行、CallMethod 尚未返回的尾部。
    call->channel->stub->Execute(&call->controller, &call->request, &call->response, completion.release());
}

bool PluginClient::RemoveChannel(const worker::PluginTarget& target)
{
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    return m_impl->m_channels.erase({target.rpcEndpoint, target.instanceId}) != 0;
}

void PluginClient::ClearChannels()
{
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    m_impl->m_channels.clear();
}

std::size_t PluginClient::ChannelCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    return m_impl->m_channels.size();
}

std::shared_ptr<PluginClient::ChannelEntry> PluginClient::GetOrCreateChannel(const worker::PluginTarget& target)
{
    const auto key = std::make_pair(target.rpcEndpoint, target.instanceId);
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
        if (m_impl->m_options.isCurrent && !m_impl->m_options.isCurrent({target.rpcEndpoint, target.instanceId})) {
            return nullptr;
        }
        const auto existing = m_impl->m_channels.find(key);
        if (existing != m_impl->m_channels.end()) {
            return existing->second;
        }
    }
    auto entry = std::make_shared<ChannelEntry>();
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = m_impl->m_options.connectTimeoutMs;
    options.timeout_ms = m_impl->m_options.rpcTimeoutMs;
    options.max_retry = 0;
    if (entry->channel.Init(target.rpcEndpoint.c_str(), &options) != 0) {
        ERRLOG("PluginClient 无法初始化 Channel: endpoint=%s", target.rpcEndpoint.c_str());
        return nullptr;
    }
    entry->stub = std::make_unique<dcp::plugin::v4::PluginRuntimeService_Stub>(&entry->channel);
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    if (m_impl->m_options.isCurrent && !m_impl->m_options.isCurrent({target.rpcEndpoint, target.instanceId})) {
        return nullptr;
    }
    return m_impl->m_channels.emplace(key, entry).first->second;
}

}  // namespace dcp

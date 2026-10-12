/**
 * @file PluginClient.cpp
 * @brief 节点到 Plugin v8 进程的 RPC Client 实现
 */

#include "PluginClient.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <exception>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/errno.pb.h>
#include <bthread/mutex.h>

#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "infra/net/Endpoint.h"
#include "platform/execution/ExecutionTransportFailure.h"
#include "plugin_runtime_v8.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
using dcp::execution_contract::ExecutionSuccess;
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
    std::unique_ptr<dcp::plugin::v8::PluginRuntimeService_Stub> stub;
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
    dcp::plugin::v8::PluginRuntimeService_Stub stub(&channel);
    dcp::plugin::v8::ProbeRequest request;
    request.set_protocol_version(protocol::v8::kExecutionProtocolVersion);
    dcp::plugin::v8::ProbeResponse response;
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
    if (response.protocol_version() != protocol::v8::kExecutionProtocolVersion || !response.has_plugin() ||
        !IsValidUuid(response.instance_id())) {
        result.message = "插件探测返回协议版本、实例或描述无效";
        return result;
    }
    auto advertisement = protocol::v8::ReadAdvertisement(response.plugin(), result.message);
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

void PluginClient::ExecuteAsync(
    node_execution::PluginTarget target, execution_contract::BoundExecution invocation,
    node_execution::TimePoint deadline, execution_contract::ExecutionDone done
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
        node_execution::PluginTarget target;
        execution::v8::ExecuteRequest request;
        execution::v8::ExecuteResponse response;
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
                auto failure =
                    ClassifyExecutionTransportFailure(controller.ErrorCode(), controller.ErrorText(), "插件");
                if (failure.retireChannel) {
                    RemoveChannel();
                }
                return std::move(failure.outcome);
            }
            auto outcome = protocol::v8::ReadOutcome(
                std::move(response), request.request_id(), selection, outputSchema, maxResultBytes
            );
            if (const auto* success = std::get_if<ExecutionSuccess>(&outcome.value)) {
                const auto& receipt = success->receipt;
                if (receipt.pluginInstanceId != target.instanceId) {
                    outcome = ExecutionOutcome::Failed(
                        ExecutionCode::kInstanceMismatch, "实际插件回执的实例不匹配", {}, std::nullopt, true
                    );
                }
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
        const auto* operation = FindPluginOperation(target.descriptor.operations, invocation.request.operation);
        if (!target.descriptor.Matches(selection) || !operation) {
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
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - node_execution::TimePoint::clock::now());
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
        protocol::v8::WriteInvocation(std::move(invocation), call->target.instanceId, &call->request);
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

std::optional<TaskReport> PluginClient::OpenStream(
    const node_execution::PluginTarget& target, execution_contract::ExecutionAuthorization metadata,
    node_execution::TimePoint deadline, TaskRelay::Session& relay
)
{
    const auto failure = [](ExecutionCode code, std::string message, execution_contract::ExecutionFact fact) {
        return TaskReport{execution_contract::ExecutionFailure{code, {}, std::nullopt, fact}, std::move(message)};
    };
    try {
        auto channel = GetOrCreateChannel(target);
        if (!channel) {
            return failure(
                ExecutionCode::kUnavailable, "无法建立固定插件的流通道", execution_contract::ExecutionFact::kNotStarted
            );
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - node_execution::TimePoint::clock::now())
                .count();
        if (remaining <= 0) {
            return failure(
                ExecutionCode::kTimeout, "插件流握手前期限已过", execution_contract::ExecutionFact::kNotStarted
            );
        }
        metadata.remainingTimeoutMs =
            static_cast<std::uint64_t>(std::min(remaining, static_cast<std::int64_t>(m_impl->m_options.rpcTimeoutMs)));
        metadata.requesterInstanceId = metadata.binding.nodeInstanceId;
        task_stream::v8::TaskStreamOpenRequest request;
        request.set_protocol_version(8);
        protocol::v8::WriteStreamAuthorization(metadata, target.instanceId, request.mutable_invocation());
        task_stream::v8::TaskStreamOpenResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(static_cast<int>(metadata.remainingTimeoutMs));
        controller.set_max_retry(0);
        controller.set_backup_request_ms(-1);
        if (!relay.Bind(controller)) {
            return failure(
                ExecutionCode::kUnavailable, "插件流已关闭或重复绑定", execution_contract::ExecutionFact::kNotStarted
            );
        }
        channel->stub->ExecuteStream(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
            const auto key = std::make_pair(target.rpcEndpoint, target.instanceId);
            const auto current = m_impl->m_channels.find(key);
            if (current != m_impl->m_channels.end() && current->second == channel) {
                m_impl->m_channels.erase(current);
            }
            auto classified = ClassifyStreamHandshakeFailure(controller.ErrorCode(), controller.ErrorText(), "插件流");
            return TaskReport{
                std::get<execution_contract::ExecutionFailure>(std::move(classified.outcome.value)),
                std::move(classified.outcome.message)
            };
        }
        if (response.protocol_version() != 8 || response.accepted() == response.has_error()) {
            return failure(
                ExecutionCode::kTransportFailure, "插件流握手响应版本或结果组合非法",
                execution_contract::ExecutionFact::kMayContinue
            );
        }
        if (response.has_error()) {
            task_stream::v8::DeliveryOutcome encoded;
            encoded.set_protocol_version(8);
            encoded.set_request_id(metadata.requestId);
            *encoded.mutable_error() = response.error();
            const auto* operation = FindPluginOperation(target.descriptor.operations, metadata.selection.operation);
            auto outcome = protocol::v8::ReadTaskReport(
                std::move(encoded), metadata.requestId, metadata.selection,
                operation ? operation->output : PayloadSchema{}, metadata.maxResultBytes
            );
            return TaskReport{
                std::get<execution_contract::ExecutionFailure>(std::move(outcome.value)), std::move(outcome.message)
            };
        }
        return std::nullopt;
    } catch (const std::exception& error) {
        return failure(
            ExecutionCode::kInternal, "插件流发起异常：" + std::string(error.what()),
            execution_contract::ExecutionFact::kMayContinue
        );
    }
}

void PluginClient::ExecuteTaskAsync(
    const node_execution::PluginTarget& target, execution_contract::ExecutionAuthorization metadata,
    payload::Payload input, std::chrono::steady_clock::time_point deadline, TaskStream& streams,
    TaskPayloadReceiverFactory receiveResult, TaskDone done
)
{
    if (!done) {
        throw std::invalid_argument("任务完成函数不得为空");
    }
    try {
        const auto* operation = FindPluginOperation(target.descriptor.operations, metadata.selection.operation);
        if (!operation || !target.descriptor.Matches(metadata.selection)) {
            done(TaskOutcome::Failed(
                ExecutionCode::kNotFound, "任务流目的合同不符", execution_contract::ExecutionFact::kNotStarted
            ));
            return;
        }
        auto entry = GetOrCreateChannel(target);
        if (!entry) {
            done(TaskOutcome::Failed(
                ExecutionCode::kUnavailable, "任务流通道不可用", execution_contract::ExecutionFact::kNotStarted
            ));
            return;
        }
        deadline = std::min(
            deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(m_impl->m_options.rpcTimeoutMs)
        );
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) {
            done(TaskOutcome::Failed(
                ExecutionCode::kTimeout, "任务流派发前期限已过", execution_contract::ExecutionFact::kNotStarted
            ));
            return;
        }
        metadata.remainingTimeoutMs = static_cast<std::uint64_t>(remaining);
        metadata.requesterInstanceId = metadata.binding.nodeInstanceId;
        task_stream::v8::TaskStreamOpenRequest request;
        request.set_protocol_version(8);
        protocol::v8::WriteStreamAuthorization(metadata, target.instanceId, request.mutable_invocation());
        TaskStreamContext context;
        context.requestId = metadata.requestId;
        context.selection = metadata.selection;
        context.outputSchema = operation->output;
        context.pluginInstanceId = metadata.binding.pluginInstanceId;
        context.inputBytes = metadata.inputBytes;
        context.maxInputBytes = target.descriptor.limits.maxInputBytes;
        context.maxResultBytes = metadata.maxResultBytes;
        context.deadline = deadline;
        context.receiveResult = std::move(receiveResult);
        context.handshakeFailure = [](int code, std::string message) {
            auto failure = ClassifyStreamHandshakeFailure(code, std::move(message), "任务流");
            return TaskOutcome{
                std::get<execution_contract::ExecutionFailure>(std::move(failure.outcome.value)),
                std::move(failure.outcome.message)
            };
        };
        auto channel = std::shared_ptr<brpc::Channel>(entry, &entry->channel);
        streams.Invoke(
            std::move(channel), *plugin::v8::PluginRuntimeService::descriptor()->FindMethodByName("ExecuteStream"),
            std::move(request), std::move(context), std::move(input), std::move(done)
        );
    } catch (const std::exception& error) {
        if (done) {
            try {
                done(TaskOutcome::Failed(
                    ExecutionCode::kInternal, "任务流派发异常：" + std::string(error.what()),
                    execution_contract::ExecutionFact::kNotStarted
                ));
            } catch (...) {
                ERRLOG("任务流拒绝通知异常");
            }
        }
    }
}

bool PluginClient::RemoveChannel(const node_execution::PluginTarget& target)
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

std::shared_ptr<PluginClient::ChannelEntry> PluginClient::GetOrCreateChannel(const node_execution::PluginTarget& target)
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
    entry->stub = std::make_unique<dcp::plugin::v8::PluginRuntimeService_Stub>(&entry->channel);
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    if (m_impl->m_options.isCurrent && !m_impl->m_options.isCurrent({target.rpcEndpoint, target.instanceId})) {
        return nullptr;
    }
    return m_impl->m_channels.emplace(key, entry).first->second;
}

}  // namespace dcp

/**
 * @file NodeExecutionClient.cpp
 * @brief 控制到执行节点的 v8 异步执行客户端实现
 */

#include "NodeExecutionClient.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/errno.pb.h>
#include <bthread/mutex.h>

#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "node_execution_v8.pb.h"
#include "platform/execution/ExecutionTransportFailure.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
using dcp::execution_contract::ExecutionSuccess;
struct NodeExecutionClient::Impl
{
    explicit Impl(NodeExecutionClientOptions options)
        : m_options(std::move(options))
    {
    }
    NodeExecutionClientOptions m_options;
    mutable bthread::Mutex m_mutex;
    std::map<ChannelKey, std::shared_ptr<ChannelEntry>> m_channels;
};
NodeExecutionClient::ChannelEntry::ChannelEntry()
    : channel(std::make_unique<brpc::Channel>())
{
}
NodeExecutionClient::ChannelEntry::~ChannelEntry() = default;
NodeExecutionClient::~NodeExecutionClient() = default;

namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

}  // namespace

NodeExecutionClient::NodeExecutionClient(NodeExecutionClientOptions options)
    : m_impl(std::make_shared<Impl>(options))
{
    if (options.connectTimeoutMs <= 0 || options.timeoutMs <= 0) {
        throw std::invalid_argument("NodeExecutionClient 连接与执行超时必须大于零");
    }
}

std::shared_ptr<NodeExecutionClient::ChannelEntry> NodeExecutionClient::GetChannel(const NodeDispatchTarget& target)
{
    if (target.endpoint.empty()) {
        return nullptr;
    }
    const ChannelKey key{target.endpoint, target.nodeInstanceId};
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
        const auto existingChannel = m_impl->m_channels.find(key);
        if (existingChannel != m_impl->m_channels.end()) {
            return existingChannel->second;
        }
    }

    auto entry = std::make_shared<ChannelEntry>();
    brpc::ChannelOptions options;
    options.connection_type = brpc::CONNECTION_TYPE_POOLED;
    options.connect_timeout_ms = m_impl->m_options.connectTimeoutMs;
    options.timeout_ms = m_impl->m_options.timeoutMs;
    options.max_retry = 0;
    if (entry->channel->Init(target.endpoint.c_str(), &options) != 0) {
        ERRLOG("无法初始化节点 v8 Channel: endpoint=%s", target.endpoint.c_str());
        return nullptr;
    }

    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    return m_impl->m_channels.emplace(key, std::move(entry)).first->second;
}

void NodeExecutionClient::ExecuteAsync(
    NodeDispatchTarget target, execution_contract::BoundExecution invocation,
    std::chrono::steady_clock::time_point deadline, execution_contract::ExecutionDone done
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
                ERRLOG("Worker完成通知发生异常");
            }
        }
    };
    struct Call
    {
        std::shared_ptr<Impl> impl;
        std::shared_ptr<ChannelEntry> channel;
        NodeDispatchTarget target;
        execution::v8::ExecuteRequest request;
        execution::v8::ExecuteResponse response;
        brpc::Controller controller;
        PluginSelection selection;
        PayloadSchema outputSchema;
        std::size_t maxResultBytes = 0;
        execution_contract::ExecutionDone done;

        ExecutionOutcome Result()
        {
            if (controller.Failed()) {
                auto failure =
                    ClassifyExecutionTransportFailure(controller.ErrorCode(), controller.ErrorText(), "Worker");
                if (failure.retireChannel) {
                    NodeExecutionClient::RemoveChannel(impl, target, channel);
                }
                return std::move(failure.outcome);
            }
            auto outcome = protocol::v8::ReadOutcome(
                std::move(response), request.request_id(), selection, outputSchema, maxResultBytes
            );
            if (const auto* success = std::get_if<ExecutionSuccess>(&outcome.value)) {
                const auto& receipt = success->receipt;
                if (receipt.pluginInstanceId != target.pluginInstanceId) {
                    return ExecutionOutcome::Failed(
                        ExecutionCode::kInstanceMismatch, "节点返回的插件实例与固定目的实例不一致", {}, std::nullopt,
                        true
                    );
                }
            }
            if (outcome.Code() == ExecutionCode::kInstanceMismatch) {
                NodeExecutionClient::RemoveChannel(impl, target, channel);
            }
            return outcome;
        }

        void Complete()
        {
            auto outcome =
                ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法处理Worker响应", {}, std::nullopt, true);
            try {
                outcome = Result();
            } catch (const std::exception& error) {
                ERRLOG("Worker响应转换异常：%s", error.what());
            } catch (...) {
                ERRLOG("Worker响应转换发生未知异常");
            }
            auto completion = std::move(done);
            try {
                completion(std::move(outcome));
            } catch (...) {
                ERRLOG("Worker完成通知发生异常");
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
            deliver(ExecutionOutcome::Rejected(ExecutionCode::kNotFound, "目标Worker不支持本次精确发布与操作合同"));
            return;
        }
        if (!IsValidUuid(target.nodeInstanceId) || !IsValidUuid(target.pluginInstanceId) ||
            invocation.request.input.ByteSize() > target.descriptor.limits.maxInputBytes ||
            invocation.maxResultBytes == 0 || invocation.maxResultBytes > target.descriptor.limits.maxResultBytes) {
            deliver(ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "Worker请求实例、关联或字节预算无效"));
            return;
        }
        call = std::make_shared<Call>();
        call->impl = m_impl;
        call->channel = GetChannel(target);
        if (!call->channel) {
            deliver(ExecutionOutcome::Rejected(ExecutionCode::kTransportFailure, "无法初始化Worker通道"));
            return;
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            deliver(ExecutionOutcome::Rejected(ExecutionCode::kTimeout, "请求期限已到，尚未向Worker发送"));
            return;
        }
        const auto budgetMs = std::min(remaining.count(), static_cast<std::int64_t>(m_impl->m_options.timeoutMs));
        invocation.remainingTimeoutMs = static_cast<std::uint64_t>(budgetMs);
        invocation.binding.pluginInstanceId = target.pluginInstanceId;
        call->selection = selection;
        call->outputSchema = operation->output;
        call->target = std::move(target);
        call->maxResultBytes = invocation.maxResultBytes;
        protocol::v8::WriteInvocation(std::move(invocation), call->target.nodeInstanceId, &call->request);
        call->controller.set_timeout_ms(static_cast<int>(budgetMs));
        call->controller.set_max_retry(0);
        completion = std::make_unique<Completion>(call);
        call->done = std::move(done);
    } catch (const std::exception& error) {
        deliver(ExecutionOutcome::Rejected(ExecutionCode::kInternal, "无法发起Worker计算：" + std::string(error.what()))
        );
        return;
    }
    // 发起者与完成通知共享 Call，覆盖同步回调已经执行、CallMethod 尚未返回的尾部。
    node::v8::NodeExecutionService_Stub stub(call->channel->channel.get());
    stub.Execute(&call->controller, &call->request, &call->response, completion.release());
}

void NodeExecutionClient::RemoveChannel(
    const std::shared_ptr<Impl>& impl, const NodeDispatchTarget& target, const std::shared_ptr<ChannelEntry>& entry
)
{
    std::lock_guard<bthread::Mutex> lock(impl->m_mutex);
    const auto existingChannel = impl->m_channels.find({target.endpoint, target.nodeInstanceId});
    if (existingChannel != impl->m_channels.end() && existingChannel->second == entry) {
        impl->m_channels.erase(existingChannel);
    }
}

std::optional<TaskReport> NodeExecutionClient::OpenStream(
    const NodeDispatchTarget& target, execution_contract::ExecutionAuthorization metadata,
    std::chrono::steady_clock::time_point deadline, TaskRelay::Session& relay
)
{
    const auto failure = [](ExecutionCode code, std::string message, execution_contract::ExecutionFact fact) {
        return TaskReport{execution_contract::ExecutionFailure{code, {}, std::nullopt, fact}, std::move(message)};
    };
    try {
        auto channel = GetChannel(target);
        if (!channel) {
            return failure(
                ExecutionCode::kUnavailable, "无法建立固定节点的流通道", execution_contract::ExecutionFact::kNotStarted
            );
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) {
            return failure(
                ExecutionCode::kTimeout, "执行节点流握手前期限已过", execution_contract::ExecutionFact::kNotStarted
            );
        }
        metadata.remainingTimeoutMs =
            static_cast<std::uint64_t>(std::min(remaining, static_cast<std::int64_t>(m_impl->m_options.timeoutMs)));
        metadata.requesterInstanceId = metadata.binding.controlInstanceId;
        task_stream::v8::TaskStreamOpenRequest request;
        request.set_protocol_version(8);
        protocol::v8::WriteStreamAuthorization(metadata, target.nodeInstanceId, request.mutable_invocation());
        task_stream::v8::TaskStreamOpenResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(static_cast<int>(metadata.remainingTimeoutMs));
        controller.set_max_retry(0);
        controller.set_backup_request_ms(-1);
        if (!relay.Bind(controller)) {
            return failure(
                ExecutionCode::kUnavailable, "执行节点流已关闭或重复绑定",
                execution_contract::ExecutionFact::kNotStarted
            );
        }
        channel->channel->CallMethod(
            node::v8::NodeExecutionService::descriptor()->FindMethodByName("ExecuteStream"), &controller, &request,
            &response, nullptr
        );
        if (controller.Failed()) {
            std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
            const auto key = std::make_pair(target.endpoint, target.nodeInstanceId);
            const auto current = m_impl->m_channels.find(key);
            if (current != m_impl->m_channels.end() && current->second == channel) {
                m_impl->m_channels.erase(current);
            }
            auto classified =
                ClassifyStreamHandshakeFailure(controller.ErrorCode(), controller.ErrorText(), "执行节点流");
            return TaskReport{
                std::get<execution_contract::ExecutionFailure>(std::move(classified.outcome.value)),
                std::move(classified.outcome.message)
            };
        }
        if (response.protocol_version() != 8 || response.accepted() == response.has_error()) {
            return failure(
                ExecutionCode::kTransportFailure, "执行节点流握手响应版本或结果组合非法",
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
            ExecutionCode::kInternal, "执行节点流发起异常：" + std::string(error.what()),
            execution_contract::ExecutionFact::kMayContinue
        );
    }
}

void NodeExecutionClient::ExecuteTaskAsync(
    const NodeDispatchTarget& target, execution_contract::ExecutionAuthorization metadata, payload::Payload input,
    std::chrono::steady_clock::time_point deadline, TaskStream& streams, TaskPayloadReceiverFactory receiveResult,
    TaskDone done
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
        auto entry = GetChannel(target);
        if (!entry) {
            done(TaskOutcome::Failed(
                ExecutionCode::kUnavailable, "任务流通道不可用", execution_contract::ExecutionFact::kNotStarted
            ));
            return;
        }
        deadline = std::min(
            deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(m_impl->m_options.timeoutMs)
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
        metadata.requesterInstanceId = metadata.binding.controlInstanceId;
        task_stream::v8::TaskStreamOpenRequest request;
        request.set_protocol_version(8);
        protocol::v8::WriteStreamAuthorization(metadata, target.nodeInstanceId, request.mutable_invocation());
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
        auto channel = std::shared_ptr<brpc::Channel>(entry, entry->channel.get());
        streams.Invoke(
            std::move(channel), *node::v8::NodeExecutionService::descriptor()->FindMethodByName("ExecuteStream"),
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

bool NodeExecutionClient::RemoveChannel(const NodeDispatchTarget& target)
{
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    return m_impl->m_channels.erase({target.endpoint, target.nodeInstanceId}) != 0;
}

std::size_t NodeExecutionClient::ChannelCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    return m_impl->m_channels.size();
}

}  // namespace dcp

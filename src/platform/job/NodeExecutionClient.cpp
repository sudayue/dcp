/**
 * @file NodeExecutionClient.cpp
 * @brief 控制到执行节点的 v9 任务发布客户端实现
 */

#include "NodeExecutionClient.h"

#include <algorithm>
#include <atomic>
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
#include "node_execution_v9.pb.h"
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
    std::map<ChannelKey, std::shared_ptr<brpc::Channel>> m_channels;
};
NodeExecutionClient::~NodeExecutionClient() = default;

namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
constexpr int kConfirmationTimeoutMs = 200;

}  // namespace

NodeExecutionClient::NodeExecutionClient(NodeExecutionClientOptions options)
    : m_impl(std::make_shared<Impl>(options))
{
    if (options.connectTimeoutMs <= 0 || options.timeoutMs <= 0) {
        throw std::invalid_argument("NodeExecutionClient 连接与执行超时必须大于零");
    }
}

std::shared_ptr<brpc::Channel> NodeExecutionClient::GetChannel(const NodeDispatchTarget& target)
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

    auto entry = std::make_shared<brpc::Channel>();
    brpc::ChannelOptions options;
    options.connection_type = brpc::CONNECTION_TYPE_POOLED;
    options.connect_timeout_ms = m_impl->m_options.connectTimeoutMs;
    options.timeout_ms = m_impl->m_options.timeoutMs;
    options.max_retry = 0;
    if (entry->Init(target.endpoint.c_str(), &options) != 0) {
        ERRLOG("无法初始化节点 v9 Channel: endpoint=%s", target.endpoint.c_str());
        return nullptr;
    }

    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    return m_impl->m_channels.emplace(key, std::move(entry)).first->second;
}

void NodeExecutionClient::RemoveChannel(
    const std::shared_ptr<Impl>& impl, const NodeDispatchTarget& target, const std::shared_ptr<brpc::Channel>& entry
)
{
    std::lock_guard<bthread::Mutex> lock(impl->m_mutex);
    const auto existingChannel = impl->m_channels.find({target.endpoint, target.nodeInstanceId});
    if (existingChannel != impl->m_channels.end() && existingChannel->second == entry) {
        impl->m_channels.erase(existingChannel);
    }
}

TaskReport NodeExecutionClient::ConfirmFailedPublication(
    const std::shared_ptr<brpc::Channel>& channel, const std::string& taskId, const std::string& nodeInstanceId,
    std::chrono::steady_clock::time_point deadline, TaskReport failure
)
{
    auto& fact = std::get<execution_contract::ExecutionFailure>(failure.value).fact;
    if (fact == execution_contract::ExecutionFact::kNotStarted) {
        return failure;
    }
    fact = execution_contract::ExecutionFact::kMayContinue;
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    if (remaining <= 0 || !IsValidUuid(taskId) || !IsValidUuid(nodeInstanceId)) {
        return failure;
    }
    try {
        execution::v9::ExecutionControlRequest request;
        request.set_protocol_version(9);
        request.set_task_id(taskId);
        request.set_expected_instance_id(nodeInstanceId);
        execution::v9::ExecutionStateResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(static_cast<int>(std::min<std::int64_t>(remaining, kConfirmationTimeoutMs)));
        controller.set_max_retry(0);
        controller.set_backup_request_ms(-1);
        node::v9::NodeExecutionService_Stub stub(channel.get());
        stub.QueryExecutionState(&controller, &request, &response, nullptr);
        if (controller.Failed() || response.protocol_version() != 9 || !response.known()) {
            return failure;
        }
        const auto state = protocol::v9::ReadExecutionState(response.state());
        if (state && state->taskId == taskId && state->phase == execution_contract::ExecutionPhase::kDrained) {
            // Drained 证明实际借用已退出，不证明从未执行，也不能补造成功正文或重新派发。
            fact = execution_contract::ExecutionFact::kUnspecified;
        }
    } catch (...) {
        WARNLOG("发布确认查询异常，保留原任务执行不确定性");
    }
    return failure;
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
        task_stream::v9::TaskStreamOpenRequest request;
        request.set_protocol_version(9);
        protocol::v9::WriteStreamAuthorization(metadata, target.nodeInstanceId, request.mutable_invocation());
        task_stream::v9::TaskStreamOpenResponse response;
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
        channel->CallMethod(
            node::v9::NodeExecutionService::descriptor()->FindMethodByName("PublishTask"), &controller, &request,
            &response, nullptr
        );
        if (controller.Failed()) {
            RemoveChannel(m_impl, target, channel);
            auto classified =
                ClassifyStreamHandshakeFailure(controller.ErrorCode(), controller.ErrorText(), "执行节点流");
            return ConfirmFailedPublication(
                channel, metadata.binding.taskId, target.nodeInstanceId, deadline,
                {std::get<execution_contract::ExecutionFailure>(std::move(classified.outcome.value)),
                 std::move(classified.outcome.message)}
            );
        }
        if (response.protocol_version() != 9 || response.accepted() == response.has_error()) {
            return ConfirmFailedPublication(
                channel, metadata.binding.taskId, target.nodeInstanceId, deadline,
                failure(
                    ExecutionCode::kTransportFailure, "执行节点流握手响应版本或结果组合非法",
                    execution_contract::ExecutionFact::kMayContinue
                )
            );
        }
        if (response.has_error()) {
            task_stream::v9::DeliveryOutcome encoded;
            encoded.set_protocol_version(9);
            encoded.set_request_id(metadata.requestId);
            *encoded.mutable_error() = response.error();
            const auto* operation = FindPluginOperation(target.descriptor.operations, metadata.selection.operation);
            auto status = protocol::v9::TaskReportReadStatus::kInvalid;
            auto outcome = protocol::v9::ReadTaskReport(
                encoded, metadata.requestId, metadata.selection,
                operation ? operation->outputEncoding : PayloadEncoding::kUnspecified, metadata.maxResultBytes, &status
            );
            if (status != protocol::v9::TaskReportReadStatus::kValid) {
                return ConfirmFailedPublication(
                    channel, metadata.binding.taskId, target.nodeInstanceId, deadline, std::move(outcome)
                );
            }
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
        const auto confirmationDeadline = deadline;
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
        task_stream::v9::TaskStreamOpenRequest request;
        request.set_protocol_version(9);
        protocol::v9::WriteStreamAuthorization(metadata, target.nodeInstanceId, request.mutable_invocation());
        TaskStreamContext context;
        context.requestId = metadata.requestId;
        context.selection = metadata.selection;
        context.inputEncoding = metadata.inputEncoding;
        context.outputEncoding = operation->outputEncoding;
        context.pluginInstanceId = metadata.binding.pluginInstanceId;
        context.inputBytes = metadata.inputBytes;
        context.maxInputBytes = target.descriptor.limits.maxInputBytes;
        context.maxResultBytes = metadata.maxResultBytes;
        context.deadline = deadline;
        context.receiveResult = std::move(receiveResult);
        auto failedHandshake = std::make_shared<std::atomic<bool>>(false);
        context.handshakeFailure = [impl = m_impl, target, entry, failedHandshake](int code, std::string message) {
            failedHandshake->store(true);
            auto failure = ClassifyStreamHandshakeFailure(code, std::move(message), "任务流");
            if (failure.retireChannel) {
                NodeExecutionClient::RemoveChannel(impl, target, entry);
            }
            return TaskOutcome{
                std::get<execution_contract::ExecutionFailure>(std::move(failure.outcome.value)),
                std::move(failure.outcome.message)
            };
        };
        TaskDone complete = [entry, taskId = metadata.binding.taskId, nodeInstanceId = target.nodeInstanceId,
                             deadline = confirmationDeadline, failedHandshake, done](TaskOutcome outcome) mutable {
            if (!outcome.IsSucceeded() && !outcome.WasNotStarted() &&
                (failedHandshake->load() || outcome.ExecutionMayContinue() ||
                 outcome.Code() == ExecutionCode::kTransportFailure || outcome.Code() == ExecutionCode::kTimeout)) {
                auto report = ConfirmFailedPublication(
                    entry, taskId, nodeInstanceId, deadline,
                    {std::get<execution_contract::ExecutionFailure>(std::move(outcome.value)),
                     std::move(outcome.message)}
                );
                outcome = {
                    std::get<execution_contract::ExecutionFailure>(std::move(report.value)), std::move(report.message)
                };
            }
            done(std::move(outcome));
        };
        auto channel = entry;
        streams.Invoke(
            std::move(channel), *node::v9::NodeExecutionService::descriptor()->FindMethodByName("PublishTask"),
            std::move(request), std::move(context), std::move(input), std::move(complete)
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

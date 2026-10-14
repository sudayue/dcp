/**
 * @file NodeExecutionClient.cpp
 * @brief 控制到执行节点的 v10 任务发布客户端实现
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
#include "node_execution_v10.pb.h"
#include "platform/execution/ExecutionTransportFailure.h"
#include "task_lifecycle.pb.h"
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

bool MatchesBinding(const NodeDispatchTarget& target, const execution_contract::ExecutionBinding& binding)
{
    return binding.nodeInstanceId == target.nodeInstanceId &&
           (target.pluginInstanceId.empty() || binding.pluginInstanceId == target.pluginInstanceId);
}

}  // namespace

NodeExecutionClient::NodeExecutionClient(NodeExecutionClientOptions options)
    : m_impl(std::make_shared<Impl>(options))
{
    if (options.connectTimeout <= 0 || options.timeout <= 0) {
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
    options.connect_timeout_ms = m_impl->m_options.connectTimeout;
    options.timeout_ms = m_impl->m_options.timeout;
    options.max_retry = 0;
    if (entry->Init(target.endpoint.c_str(), &options) != 0) {
        ERRLOG("无法初始化节点 v10 Channel: endpoint=%s", target.endpoint.c_str());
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
        execution::v10::QueryExecutionStateRequest request;

        request.set_task_id(taskId);
        request.set_expected_instance_id(nodeInstanceId);
        execution::v10::ExecutionStateResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(static_cast<int>(std::min<std::int64_t>(remaining, kConfirmationTimeoutMs)));
        controller.set_max_retry(0);
        controller.set_backup_request_ms(-1);
        execution::v10::ExecutionControlService_Stub stub(channel.get());
        stub.QueryExecutionState(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            return failure;
        }
        std::string queryError;
        const auto state = protocol::v10::ReadExecutionStateResponse(response, taskId, queryError);
        if (!queryError.empty()) {
            WARNLOG("发布确认状态查询失败：taskId=%s，%s", taskId.c_str(), queryError.c_str());
        }
        if (state && state->taskId == taskId && state->phase == execution_contract::ExecutionPhase::kDrained) {
            // Drained 证明实际借用已退出，不证明从未执行，也不能补造成功正文或重新派发。
            fact = execution_contract::ExecutionFact::kUnspecified;
        }
    } catch (...) {
        WARNLOG("发布确认查询异常，保留原任务执行不确定性");
    }
    return failure;
}

std::variant<TaskStreamContract, TaskReport> NodeExecutionClient::OpenStream(
    const NodeDispatchTarget& target, execution_contract::ExecutionAuthorization metadata, TaskRelay::Session& relay,
    TaskStreamContract contract
)
{
    const auto deadline = contract.request.deadline;
    const auto failure = [](ExecutionCode code, std::string message, execution_contract::ExecutionFact fact) {
        return TaskReport{execution_contract::ExecutionFailure{code, {}, std::nullopt, fact}, std::move(message)};
    };
    try {
        if (!MatchesBinding(target, metadata.binding)) {
            return failure(
                ExecutionCode::kInstanceMismatch, "发布目标实例与任务绑定不符",
                execution_contract::ExecutionFact::kNotStarted
            );
        }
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
        metadata.remainingTimeout =
            static_cast<std::uint64_t>(std::min(remaining, static_cast<std::int64_t>(m_impl->m_options.timeout)));
        metadata.requesterInstanceId = metadata.binding.controlInstanceId;
        task::v10::BoundTaskHeader request;

        protocol::v10::WriteStreamAuthorization(metadata, target.nodeInstanceId, &request);
        task::v10::BoundTaskResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(static_cast<int>(metadata.remainingTimeout));
        controller.set_max_retry(0);
        controller.set_backup_request_ms(-1);
        if (!relay.Bind(controller)) {
            return failure(
                ExecutionCode::kUnavailable, "执行节点流已关闭或重复绑定",
                execution_contract::ExecutionFact::kNotStarted
            );
        }
        channel->CallMethod(
            node::v10::NodeExecutionService::descriptor()->FindMethodByName("PublishTask"), &controller, &request,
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
        if (response.has_remaining_timeout() == response.has_error()) {
            return ConfirmFailedPublication(
                channel, metadata.binding.taskId, target.nodeInstanceId, deadline,
                failure(
                    ExecutionCode::kTransportFailure, "执行节点流握手响应版本或结果组合非法",
                    execution_contract::ExecutionFact::kMayContinue
                )
            );
        }
        if (response.has_error()) {
            task::v10::DeliveryOutcome encoded;

            encoded.set_request_id(metadata.requestId);
            *encoded.mutable_error() = response.error();
            const auto* operation = FindPluginOperation(target.descriptor.operations, metadata.selection.operation);
            auto status = protocol::v10::TaskReportReadStatus::kInvalid;
            auto outcome = protocol::v10::ReadTaskReport(
                encoded, metadata.requestId, metadata.selection,
                operation ? operation->outputEncoding : PayloadEncoding::kUnspecified, metadata.maxResultSize, &status
            );
            if (status != protocol::v10::TaskReportReadStatus::kValid) {
                return ConfirmFailedPublication(
                    channel, metadata.binding.taskId, target.nodeInstanceId, deadline, std::move(outcome)
                );
            }
            return TaskReport{
                std::get<execution_contract::ExecutionFailure>(std::move(outcome.value)), std::move(outcome.message)
            };
        }
        return contract;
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
        if (!MatchesBinding(target, metadata.binding)) {
            done(TaskOutcome::Failed(
                ExecutionCode::kInstanceMismatch, "发布目标实例与任务绑定不符",
                execution_contract::ExecutionFact::kNotStarted
            ));
            return;
        }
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
        deadline =
            std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(m_impl->m_options.timeout));
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) {
            done(TaskOutcome::Failed(
                ExecutionCode::kTimeout, "任务流派发前期限已过", execution_contract::ExecutionFact::kNotStarted
            ));
            return;
        }
        metadata.remainingTimeout = static_cast<std::uint64_t>(remaining);
        metadata.requesterInstanceId = metadata.binding.controlInstanceId;
        task::v10::BoundTaskHeader request;

        protocol::v10::WriteStreamAuthorization(metadata, target.nodeInstanceId, &request);
        TaskStreamContract contract;
        contract.request.requestId = metadata.requestId;
        contract.selection = metadata.selection;
        contract.inputEncoding = metadata.inputEncoding;
        contract.outputEncoding = operation->outputEncoding;
        contract.pluginInstanceId = metadata.binding.pluginInstanceId;
        contract.request.inputSize = metadata.inputSize;
        contract.request.maxInputSize = target.descriptor.limits.maxInputSize;
        contract.request.maxResultSize = metadata.maxResultSize;
        contract.request.deadline = deadline;
        TaskStreamSourceCallbacks callbacks;
        callbacks.receiveResult = std::move(receiveResult);
        auto failedHandshake = std::make_shared<std::atomic<bool>>(false);
        auto handshakeFailure = [impl = m_impl, target, entry, failedHandshake](int code, std::string message) {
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
        callbacks.complete = [entry, taskId = metadata.binding.taskId, nodeInstanceId = target.nodeInstanceId,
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
            std::move(channel), *node::v10::NodeExecutionService::descriptor()->FindMethodByName("PublishTask"),
            std::move(request), std::move(contract), std::move(input), std::move(callbacks), std::move(handshakeFailure)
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

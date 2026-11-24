/**
 * @file NodeExecutionClient.cpp
 * @brief 控制到执行节点的 任务发布客户端实现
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
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/errno.pb.h>
#include <bthread/mutex.h>

#include "infra/log/Log.h"
#include "node_execution.pb.h"
#include "platform/execution/ExecutionTransportFailure.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
struct NodeExecutionClient::Impl
{
    Impl(
        NodeExecutionClientOptions options, std::function<bool(const NodeSessionIdentity&)> current, ConfirmedExit exit
    )
        : m_options(options)
        , isCurrent(std::move(current))
        , confirmedExit(std::move(exit))
    {
    }
    TaskReport ConfirmFailedPublication(
        const std::shared_ptr<brpc::Channel>& channel, const std::string& taskId, const std::string& nodeInstanceId,
        std::chrono::steady_clock::time_point deadline, TaskReport failure
    ) const;

    NodeExecutionClientOptions m_options;
    std::function<bool(const NodeSessionIdentity&)> isCurrent;
    const ConfirmedExit confirmedExit;
    mutable bthread::Mutex m_mutex;
    std::map<ChannelKey, std::shared_ptr<brpc::Channel>> m_channels;
};
NodeExecutionClient::~NodeExecutionClient() = default;

namespace {

using execution_contract::ExecutionCode;
constexpr int kConfirmationTimeoutMs = 200;

bool MatchesBinding(const NodeDispatchTarget& target, const execution_contract::ExecutionBinding& binding)
{
    return binding.nodeInstanceId == target.nodeInstanceId &&
           (target.pluginInstanceId.empty() || binding.pluginInstanceId == target.pluginInstanceId);
}

/** 同一次发布的早拒绝、发起异常和流回调共用完成权；捕获保留至真实通信尾部。 */
class PublicationCompletion
{
public:
    explicit PublicationCompletion(TaskDone done)
        : m_done(std::move(done))
    {
    }

    void Complete(TaskOutcome outcome) noexcept
    {
        if (!m_notified.exchange(true)) {
            Notify(m_done, std::move(outcome));
        }
    }

    static void Notify(const TaskDone& done, TaskOutcome outcome) noexcept
    {
        try {
            done(std::move(outcome));
        } catch (...) {
            ERRLOG("任务流完成通知异常，完成权已交付");
        }
    }

private:
    const TaskDone m_done;
    std::atomic<bool> m_notified{false};
};

}  // namespace

NodeExecutionClient::NodeExecutionClient(
    NodeExecutionClientOptions options, std::function<bool(const NodeSessionIdentity&)> current,
    ConfirmedExit confirmedExit
)
    : m_impl(std::make_shared<Impl>(options, std::move(current), std::move(confirmedExit)))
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
        const bool cacheable = !m_impl->isCurrent || m_impl->isCurrent({target.endpoint, target.nodeInstanceId});
        const auto existingChannel = m_impl->m_channels.find(key);
        if (existingChannel != m_impl->m_channels.end()) {
            auto entry = existingChannel->second;
            if (!cacheable) {
                m_impl->m_channels.erase(existingChannel);
            }
            return entry;
        }
    }

    auto entry = std::make_shared<brpc::Channel>();
    brpc::ChannelOptions options;
    options.connection_type = brpc::CONNECTION_TYPE_POOLED;
    options.connection_group = target.nodeInstanceId;
    options.connect_timeout_ms = m_impl->m_options.connectTimeout;
    options.timeout_ms = m_impl->m_options.timeout;
    options.max_retry = 0;
    options.backup_request_ms = -1;
    if (entry->Init(target.endpoint.c_str(), &options) != 0) {
        ERRLOG("无法初始化节点 RPC Channel: endpoint=%s", target.endpoint.c_str());
        return nullptr;
    }

    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    // 初始化期间目录可能已移除旧代；清理通知先到也不能被迟到的安装反向恢复。
    if (m_impl->isCurrent && !m_impl->isCurrent({target.endpoint, target.nodeInstanceId})) {
        return entry;
    }
    return m_impl->m_channels.try_emplace(key, std::move(entry)).first->second;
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

TaskReport NodeExecutionClient::Impl::ConfirmFailedPublication(
    const std::shared_ptr<brpc::Channel>& channel, const std::string& taskId, const std::string& nodeInstanceId,
    std::chrono::steady_clock::time_point deadline, TaskReport failure
) const
{
    auto& fact = std::get<execution_contract::ExecutionFailure>(failure.value).fact;
    if (fact == execution_contract::ExecutionFact::kNotStarted) {
        return failure;
    }
    fact = execution_contract::ExecutionFact::kMayContinue;
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    if (remaining <= 0) {
        return failure;
    }
    try {
        dcp::execution::QueryExecutionStateRequest request;

        request.set_task_id(taskId);
        request.set_expected_instance_id(nodeInstanceId);
        dcp::execution::ExecutionStateResponse response;
        brpc::Controller controller;
        const auto confirmationTimeoutMs = static_cast<int>(std::min<std::int64_t>(remaining, kConfirmationTimeoutMs));
        controller.set_timeout_ms(confirmationTimeoutMs);
        dcp::execution::ExecutionControlService_Stub stub(channel.get());
        stub.QueryExecutionState(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            return failure;
        }
        const auto result = protocol::ReadExecutionStateResponse(response, taskId);
        if (const auto* error = std::get_if<std::string>(&result)) {
            WARNLOG("发布确认状态查询失败：taskId=%s，%s", taskId.c_str(), error->c_str());
        }
        const auto* state = std::get_if<execution_contract::ExecutionState>(&result);
        if (state && state->phase == execution_contract::ExecutionPhase::kDrained) {
            // Drained 证明实际借用已退出，不证明从未执行，也不能补造成功正文或重新派发。
            fact = execution_contract::ExecutionFact::kUnspecified;
            if (confirmedExit) {
                confirmedExit(*state, nodeInstanceId);
            }
        }
    } catch (...) {
        WARNLOG("发布确认查询或退出通知异常");
    }
    return failure;
}

std::variant<TaskStreamContract, TaskReport> NodeExecutionClient::OpenStream(
    const NodeDispatchTarget& target, execution_contract::ExecutionAssignment metadata, TaskRelay::Session& relay,
    TaskStreamContract contract
)
{
    const auto deadline = contract.request.deadline;
    bool publicationAttempted = false;
    const auto failure = [](ExecutionCode code, std::string message, execution_contract::ExecutionFact fact) {
        return TaskReport{execution_contract::ExecutionFailure{code, {}, std::nullopt, fact}, std::move(message)};
    };
    const auto exceptionFailure = [&](const char* detail) noexcept {
        const auto fact = publicationAttempted ? execution_contract::ExecutionFact::kMayContinue
                                               : execution_contract::ExecutionFact::kNotStarted;
        TaskReport report{execution_contract::ExecutionFailure{ExecutionCode::kInternal, {}, std::nullopt, fact}, {}};
        try {
            report.message = "执行节点流发起异常";
            if (detail) {
                report.message += "：";
                report.message += detail;
            }
        } catch (...) {
            // 错误文本分配失败也保留原完成责任和准确执行事实。
            report.message.clear();
        }
        return report;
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
        const auto startedAt = std::chrono::steady_clock::now();
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - startedAt).count();
        if (remaining <= 0) {
            return failure(
                ExecutionCode::kTimeout, "执行节点流握手前期限已过", execution_contract::ExecutionFact::kNotStarted
            );
        }
        dcp::task::TaskAssignment request;

        protocol::WriteAssignment(metadata, deadline, &request);
        dcp::task::BoundTaskResponse response;
        brpc::Controller controller;
        const auto handshakeTimeoutMs =
            static_cast<int>(std::min(remaining, static_cast<std::int64_t>(m_impl->m_options.timeout)));
        controller.set_timeout_ms(handshakeTimeoutMs);
        if (!relay.Bind(controller)) {
            return failure(
                ExecutionCode::kUnavailable, "执行节点流已关闭或重复绑定",
                execution_contract::ExecutionFact::kNotStarted
            );
        }
        const auto* method = dcp::node::NodeExecutionService::descriptor()->FindMethodByName("PublishTask");
        // Bind 只安装流；从实际调用 RPC 起，异常不能证明请求尚未到达远端。
        publicationAttempted = true;
        channel->CallMethod(method, &controller, &request, &response, nullptr);
        if (controller.Failed()) {
            RemoveChannel(m_impl, target, channel);
            auto classified =
                ClassifyStreamHandshakeFailure(controller.ErrorCode(), controller.ErrorText(), "执行节点流");
            TaskReport publicationFailure{
                std::get<execution_contract::ExecutionFailure>(std::move(classified.outcome.value)),
                std::move(classified.outcome.message)
            };
            return m_impl->ConfirmFailedPublication(
                channel, metadata.binding.taskId, target.nodeInstanceId, deadline, std::move(publicationFailure)
            );
        }
        if (response.has_remaining_timeout() == response.has_error() ||
            (response.has_remaining_timeout() &&
             (response.remaining_timeout() == 0 || response.remaining_timeout() > request.remaining_timeout()))) {
            auto publicationFailure = failure(
                ExecutionCode::kTransportFailure, "执行节点流握手响应组合或期限非法",
                execution_contract::ExecutionFact::kMayContinue
            );
            return m_impl->ConfirmFailedPublication(
                channel, metadata.binding.taskId, target.nodeInstanceId, deadline, std::move(publicationFailure)
            );
        }
        if (response.has_error()) {
            execution_contract::ExecutionFailure rejected;
            std::string message;
            if (!protocol::ReadExecutionError(response.error(), rejected, message)) {
                auto publicationFailure = failure(
                    ExecutionCode::kInstanceMismatch, "发布握手返回非法错误",
                    execution_contract::ExecutionFact::kMayContinue
                );
                return m_impl->ConfirmFailedPublication(
                    channel, metadata.binding.taskId, target.nodeInstanceId, deadline, std::move(publicationFailure)
                );
            }
            return TaskReport{std::move(rejected), std::move(message)};
        }
        contract.request.deadline = TightenTaskDeadline(deadline, startedAt, response.remaining_timeout());
        if (contract.request.deadline <= std::chrono::steady_clock::now()) {
            return failure(
                ExecutionCode::kTimeout, "执行节点流握手结束时期限已过", execution_contract::ExecutionFact::kNotStarted
            );
        }
        if (!relay.BindHandshakeContract(contract)) {
            return failure(
                ExecutionCode::kNotDispatched, "执行节点流握手期间合同失效或流已关闭",
                execution_contract::ExecutionFact::kNotStarted
            );
        }
        return contract;
    } catch (const std::exception& error) {
        return exceptionFailure(error.what());
    } catch (...) {
        return exceptionFailure(nullptr);
    }
}

void NodeExecutionClient::ExecuteTaskAsync(
    const NodeDispatchTarget& target, BoundExecution execution, TaskStream& streams,
    TaskPayloadReceiverFactory receiveResult, TaskDone done
)
{
    if (!done) {
        throw std::invalid_argument("任务完成函数不得为空");
    }
    const auto& metadata = execution.assignment;
    const auto deadline = execution.deadline;
    std::shared_ptr<PublicationCompletion> completion;
    try {
        completion = std::make_shared<PublicationCompletion>(std::move(done));
        if (!MatchesBinding(target, metadata.binding)) {
            completion->Complete(TaskOutcome::Failed(
                ExecutionCode::kInstanceMismatch, "发布目标实例与任务绑定不符",
                execution_contract::ExecutionFact::kNotStarted
            ));
            return;
        }
        const auto& enabled = target.operation;
        if (enabled.operation.name != metadata.selection.operation || target.release != metadata.selection.release ||
            ValidatePayloadEncoding(metadata.selectedOutputEncoding) ||
            !ResolveOutputEncoding(enabled.operation, metadata.selectedOutputEncoding)) {
            completion->Complete(TaskOutcome::Failed(
                ExecutionCode::kNotFound, "任务流目的合同不符", execution_contract::ExecutionFact::kNotStarted
            ));
            return;
        }
        auto entry = GetChannel(target);
        if (!entry) {
            completion->Complete(TaskOutcome::Failed(
                ExecutionCode::kUnavailable, "任务流通道不可用", execution_contract::ExecutionFact::kNotStarted
            ));
            return;
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) {
            completion->Complete(TaskOutcome::Failed(
                ExecutionCode::kTimeout, "任务流派发前期限已过", execution_contract::ExecutionFact::kNotStarted
            ));
            return;
        }
        TaskStreamContract contract;
        contract.request.requestId = metadata.requestId;
        contract.selection = metadata.selection;
        contract.inputEncoding = enabled.operation.inputEncoding;
        contract.outputEncoding = metadata.selectedOutputEncoding;
        contract.pluginInstanceId = metadata.binding.pluginInstanceId;
        contract.request.inputSize = execution.input.ByteSize();
        contract.request.maxInputSize = enabled.maxInputBytes;
        contract.request.maxResultSize = enabled.maxResultBytes;
        contract.request.deadline = deadline;
        TaskStreamSourceCallbacks callbacks;
        callbacks.receiveResult = std::move(receiveResult);
        enum class PublicationReceipt
        {
            kUnconfirmed,
            kHandshakeFailed,
            kResultReceived
        };
        auto receipt = std::make_shared<std::atomic<PublicationReceipt>>(PublicationReceipt::kUnconfirmed);
        callbacks.resultReceived = [receipt](TaskReport) { receipt->store(PublicationReceipt::kResultReceived); };
        auto handshakeFailure = [impl = m_impl, target, entry, receipt](int code, std::string message) {
            receipt->store(PublicationReceipt::kHandshakeFailed);
            auto failure = ClassifyStreamHandshakeFailure(code, std::move(message), "任务流");
            if (failure.retireChannel) {
                NodeExecutionClient::RemoveChannel(impl, target, entry);
            }
            return TaskOutcome{
                std::get<execution_contract::ExecutionFailure>(std::move(failure.outcome.value)),
                std::move(failure.outcome.message)
            };
        };
        callbacks.complete = [impl = m_impl, entry, taskId = metadata.binding.taskId,
                              nodeInstanceId = target.nodeInstanceId, deadline, receipt,
                              completion](TaskOutcome outcome) mutable {
            const auto observed = receipt->load();
            // 已完整接管的业务错误不能由本跳 Drained 改写；其 MayContinue 还可能描述未退出的子执行。
            if (observed != PublicationReceipt::kResultReceived && !outcome.IsSucceeded() && !outcome.WasNotStarted() &&
                (observed == PublicationReceipt::kHandshakeFailed || outcome.ExecutionMayContinue() ||
                 outcome.Code() == ExecutionCode::kTransportFailure || outcome.Code() == ExecutionCode::kTimeout)) {
                TaskReport publicationFailure{
                    std::get<execution_contract::ExecutionFailure>(std::move(outcome.value)), std::move(outcome.message)
                };
                auto report = impl->ConfirmFailedPublication(
                    entry, taskId, nodeInstanceId, deadline, std::move(publicationFailure)
                );
                outcome = {
                    std::get<execution_contract::ExecutionFailure>(std::move(report.value)), std::move(report.message)
                };
            }
            completion->Complete(std::move(outcome));
        };
        callbacks.handshakeFailure = std::move(handshakeFailure);
        auto channel = entry;
        streams.Invoke(
            std::move(channel), *dcp::node::NodeExecutionService::descriptor()->FindMethodByName("PublishTask"),
            std::move(execution), std::move(contract), std::move(callbacks)
        );
    } catch (const std::exception& error) {
        auto failure = TaskOutcome::Failed(
            ExecutionCode::kInternal, "任务流派发异常：" + std::string(error.what()),
            execution_contract::ExecutionFact::kNotStarted
        );
        if (completion) {
            completion->Complete(std::move(failure));
        } else {
            // 完成对象分配失败时尚未接管 done，也没有开始通信。
            PublicationCompletion::Notify(done, std::move(failure));
        }
    } catch (...) {
        auto failure = TaskOutcome::Failed(
            ExecutionCode::kInternal, "任务流派发发生未知异常", execution_contract::ExecutionFact::kNotStarted
        );
        if (completion) {
            completion->Complete(std::move(failure));
        } else {
            PublicationCompletion::Notify(done, std::move(failure));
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

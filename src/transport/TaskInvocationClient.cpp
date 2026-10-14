
#include "TaskInvocationClient.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <google/protobuf/descriptor.h>

#include "ExecutionCodec.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "infra/net/Endpoint.h"
#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "workflow.pb.h"

namespace dcp {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
constexpr int kControlTimeoutMs = 200;

void ValidateTaskRpcBinding(const TaskRpcBinding& binding)
{
    const auto check = [](const google::protobuf::MethodDescriptor* method, const char* fullName,
                          const google::protobuf::Descriptor* input, const google::protobuf::Descriptor* output) {
        return method && method->full_name() == fullName && method->input_type() == input &&
               method->output_type() == output;
    };
    if ((binding.confirmTaskBinding != nullptr) == (binding.claimExecution != nullptr)) {
        throw std::invalid_argument("任务 RPC 必须明确选择绑定确认或执行权领取");
    }
    const auto* header = task::v10::BoundTaskHeader::descriptor();
    const auto* response = task::v10::BoundTaskResponse::descriptor();
    if ((binding.confirmTaskBinding &&
         !check(binding.confirmTaskBinding, "dcp.task.v10.TaskControlService.ConfirmTaskBinding", header, response)) ||
        (binding.claimExecution &&
         !check(binding.claimExecution, "dcp.task.v10.PluginTaskService.ClaimExecution", header, response)) ||
        !check(
            binding.reportExecutionState, "dcp.execution.v10.ExecutionReportService.ReportExecutionState",
            execution::v10::ExecutionStateReport::descriptor(), execution::v10::ExecutionControlResponse::descriptor()
        ) ||
        !check(
            binding.cancelChild, "dcp.workflow.v10.WorkflowService.CancelChild",
            workflow::v10::CancelChildRequest::descriptor(), execution::v10::ExecutionControlResponse::descriptor()
        ) ||
        !check(
            binding.invokeChildStream, "dcp.workflow.v10.WorkflowService.InvokeChildStream",
            workflow::v10::ChildTaskHeader::descriptor(), workflow::v10::ChildTaskResponse::descriptor()
        ) ||
        (binding.queryTaskDelivery &&
         (!binding.claimExecution ||
          !check(
              binding.queryTaskDelivery, "dcp.task.v10.PluginTaskService.QueryTaskDelivery",
              task::v10::QueryTaskDeliveryRequest::descriptor(), task::v10::QueryTaskDeliveryResponse::descriptor()
          )))) {
        throw std::invalid_argument("任务 RPC 方法所属服务或消息合同不匹配");
    }
}

void Deliver(TaskDone done, TaskOutcome outcome) noexcept
{
    if (!done) {
        return;
    }
    try {
        done(std::move(outcome));
    } catch (...) {
        ERRLOG("子任务流完成通知异常，完成权不再交付");
    }
}
}  // namespace

struct TaskInvocationClient::State : std::enable_shared_from_this<State>
{
    enum class AdmissionPhase
    {
        kOpen,
        kInvocationsClosed,
        kClosed,
    };
    enum class CallKind
    {
        kInvocation,
        kControl,
    };
    struct CallEntry
    {
        std::function<void()> cancel;
        CallKind kind;
    };
    struct Permit
    {
        std::shared_ptr<State> state;
        std::uint64_t key = 0;
        ~Permit()
        {
            if (key != 0) {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->calls.erase(key);
                state->condition.notify_all();
            }
        }
    };

    struct Authorization
    {
        Permit permit;
        task::v10::BoundTaskHeader request;
        task::v10::BoundTaskResponse response;
        brpc::Controller controller;
    };
    struct AuthorizationQuery
    {
        Permit permit;
        task::v10::QueryTaskDeliveryRequest request;
        task::v10::QueryTaskDeliveryResponse response;
        brpc::Controller controller;
    };

    template <typename Request>
    struct ControlCall
    {
        // 同步控制 RPC 也拥有完整请求与尾部；Permit 最后归还。
        Permit permit;
        Request request;
        execution::v10::ExecutionControlResponse response;
        brpc::Controller controller;
    };

    bool Track(Permit& permit, brpc::CallId callId, CallKind kind = CallKind::kInvocation)
    {
        return TrackCancellation(permit, [callId] { brpc::StartCancel(callId); }, kind);
    }
    bool TrackCancellation(Permit& permit, std::function<void()> cancel, CallKind kind = CallKind::kInvocation)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (phase == AdmissionPhase::kClosed ||
            (phase == AdmissionPhase::kInvocationsClosed && kind == CallKind::kInvocation)) {
            return false;
        }
        const auto key = ++sequence;
        calls.emplace(key, CallEntry{std::move(cancel), kind});
        permit.key = key;
        return true;
    }

    State(const std::string& endpoint, TaskRpcBinding selectedBinding, int timeout)
        : binding(std::move(selectedBinding))
        , timeout(timeout)
    {
        net::RequireFixed("子调用 endpoint", endpoint);
        ValidateTaskRpcBinding(binding);
        if (timeout <= 0) {
            throw std::invalid_argument("子调用超时必须大于零");
        }
        brpc::ChannelOptions options;
        options.protocol = "baidu_std";
        options.connect_timeout_ms = std::min(timeout, 3000);
        options.timeout_ms = timeout;
        options.max_retry = 0;
        options.backup_request_ms = -1;
        if (channel.Init(endpoint.c_str(), &options) != 0) {
            throw std::runtime_error("无法初始化子调用 Channel");
        }
    }

    bool Report(const execution_contract::ExecutionState& state, const std::string& expectedInstanceId)
    {
        ControlCall<execution::v10::ExecutionStateReport> call;
        call.permit.state = shared_from_this();
        protocol::v10::WriteExecutionState(state, call.request.mutable_state());
        call.request.set_reporter_instance_id(callerInstanceId);

        call.request.set_expected_instance_id(expectedInstanceId);
        // 沿用退出控制的短期限，不能继承业务执行的长超时。
        call.controller.set_timeout_ms(std::min(timeout, kControlTimeoutMs));
        if (!Track(call.permit, call.controller.call_id(), CallKind::kControl)) {
            return false;
        }
        channel.CallMethod(binding.reportExecutionState, &call.controller, &call.request, &call.response, nullptr);
        return !call.controller.Failed() && call.response.accepted();
    }

    bool CancelChild(
        const std::string& caller, const std::string& requestId, const std::string& expectedInstanceId,
        const std::string& callerPluginInstanceId
    )
    {
        ControlCall<workflow::v10::CancelChildRequest> call;
        call.permit.state = shared_from_this();
        call.request.set_caller_task_id(caller);
        call.request.set_requester_instance_id(callerInstanceId);
        call.request.set_caller_plugin_instance_id(callerPluginInstanceId);
        call.request.set_child_request_id(requestId);
        call.request.set_expected_instance_id(expectedInstanceId);

        call.controller.set_timeout_ms(std::min(timeout, kControlTimeoutMs));
        if (!Track(call.permit, call.controller.call_id(), CallKind::kControl)) {
            return false;
        }
        channel.CallMethod(binding.cancelChild, &call.controller, &call.request, &call.response, nullptr);
        return !call.controller.Failed() && call.response.accepted();
    }

    void Close(AdmissionPhase requestedPhase)
    {
        std::vector<std::function<void()>> pending;
        {
            std::lock_guard<std::mutex> lock(mutex);
            phase = std::max(phase, requestedPhase);
            for (const auto& [key, entry] : calls) {
                (void)key;
                if (phase == AdmissionPhase::kClosed || entry.kind == CallKind::kInvocation) {
                    pending.push_back(entry.cancel);
                }
            }
        }
        for (const auto& cancel : pending) {
            cancel();
        }
    }

    TaskRpcBinding binding;
    int timeout;
    std::string endpoint;
    std::string callerInstanceId;
    brpc::Channel channel;
    std::mutex mutex;
    std::condition_variable condition;
    // 取消端口只持有带代次 CallId 或弱流记录；Close 在锁外执行，不借 Controller。
    std::map<std::uint64_t, CallEntry> calls;
    std::uint64_t sequence = 0;
    AdmissionPhase phase = AdmissionPhase::kOpen;
};

TaskInvocationClient::TaskInvocationClient(
    std::string endpoint, TaskRpcBinding binding, std::string callerInstanceId, int timeout
)
    : m_state(std::make_shared<State>(endpoint, std::move(binding), timeout))
{
    if (!IsValidUuid(callerInstanceId)) {
        throw std::invalid_argument("任务客户端调用实例必须为有效 UUID");
    }
    m_state->callerInstanceId = std::move(callerInstanceId);
    m_state->endpoint = std::move(endpoint);
}

TaskInvocationClient::~TaskInvocationClient()
{
    Close();
}

std::function<void()> TaskInvocationClient::InvokeTaskAsync(
    execution_contract::ChildCallMetadata metadata, payload::Payload input,
    std::chrono::steady_clock::time_point deadline, TaskStream& streams, TaskPayloadReceiverFactory receiveResult,
    TaskDone done, const std::string& expectedInstanceId
)
{
    if (!done) {
        throw std::invalid_argument("子任务完成函数不得为空");
    }
    struct Call
    {
        // Permit 最后归还，完成捕获及握手和流的真实尾部共同拥有本记录。
        State::Permit permit;
        enum class Starting
        {
            kPending,
            kCancelled
        };
        std::mutex mutex;
        // 通知权与通信阶段独立；通知后保留业务捕获，析构完成后 Permit 才归还。
        TaskDone done;
        bool completionDelivered = false;
        std::variant<Starting, std::weak_ptr<TaskStream::Session>> transport = Starting::kPending;
        void Complete(TaskOutcome outcome)
        {
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (completionDelivered) {
                    return;
                }
                completionDelivered = true;
            }
            // 发起者或角色快照持有 Call；业务捕获稳定，不需在领取通知时复制或移出。
            try {
                done(std::move(outcome));
            } catch (...) {
                ERRLOG("子任务流完成通知异常，完成权不再交付");
            }
        }
        void Cancel()
        {
            std::shared_ptr<TaskStream::Session> session;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (auto* attached = std::get_if<std::weak_ptr<TaskStream::Session>>(&transport)) {
                    session = attached->lock();
                } else {
                    transport = Starting::kCancelled;
                }
            }
            if (session) {
                session->Cancel();
            }
        }
        void Attach(const std::shared_ptr<TaskStream::Session>& session)
        {
            bool cancel;
            {
                std::lock_guard<std::mutex> lock(mutex);
                const auto* starting = std::get_if<Starting>(&transport);
                cancel = starting && *starting == Starting::kCancelled;
                transport = std::weak_ptr<TaskStream::Session>(session);
            }
            if (cancel && session) {
                session->Cancel();
            }
        }
    };
    std::shared_ptr<Call> call;
    try {
        if (!m_state->binding.invokeChildStream) {
            Deliver(
                std::move(done),
                TaskOutcome::Failed(
                    ExecutionCode::kUnavailable, "子任务流方法未装配", execution_contract::ExecutionFact::kNotStarted
                )
            );
            return {};
        }
        deadline = std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(m_state->timeout));
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) {
            Deliver(
                std::move(done),
                TaskOutcome::Failed(
                    ExecutionCode::kTimeout, "子任务流发起前已超期", execution_contract::ExecutionFact::kNotStarted
                )
            );
            return {};
        }
        metadata.call.remainingTimeout = static_cast<std::uint64_t>(remaining);
        metadata.requesterInstanceId = m_state->callerInstanceId;
        metadata.callerPluginInstanceId = m_state->callerInstanceId;
        TaskStreamChildRequest child;
        child.request.requestId = metadata.call.requestId;
        child.requestedSelection = metadata.call.selection;
        if (metadata.call.inputEncoding != PayloadEncoding::kUnspecified) {
            child.inputEncoding = metadata.call.inputEncoding;
        }
        child.request.inputSize = metadata.call.inputSize;
        child.request.maxInputSize = std::max<std::size_t>(1, metadata.call.inputSize);
        child.request.maxResultSize = metadata.call.maxResultSize;
        child.request.deadline = deadline;
        TaskStreamSourceCallbacks callbacks;
        callbacks.receiveResult = std::move(receiveResult);
        workflow::v10::ChildTaskHeader request;
        protocol::v10::WriteChildMetadata(metadata, expectedInstanceId, &request);

        call = std::make_shared<Call>();
        call->permit.state = m_state;
        call->done = std::move(done);
        if (!m_state->TrackCancellation(call->permit, [weak = std::weak_ptr<Call>(call)] {
                if (auto active = weak.lock()) {
                    active->Cancel();
                }
            })) {
            call->Complete(TaskOutcome::Failed(
                ExecutionCode::kUnavailable, "子任务流客户端已关闭", execution_contract::ExecutionFact::kNotStarted
            ));
            return {};
        }
        auto channel = std::shared_ptr<brpc::Channel>(m_state, &m_state->channel);
        callbacks.complete = [call](TaskOutcome result) { call->Complete(std::move(result)); };
        auto session = streams.Invoke(
            std::move(channel), *m_state->binding.invokeChildStream, std::move(request), std::move(child),
            std::move(input), std::move(callbacks)
        );
        call->Attach(session);
        if (!session) {
            return {};
        }
        return [session, state = m_state, caller = metadata.callerTaskId, requestId = metadata.call.requestId,
                expectedInstanceId, callerPluginInstanceId = metadata.callerPluginInstanceId] {
            try {
                state->CancelChild(caller, requestId, expectedInstanceId, callerPluginInstanceId);
            } catch (...) {
                ERRLOG("子任务取消报告异常，仍取消本跳流");
            }
            session->Cancel();
        };
    } catch (const std::exception& error) {
        auto failure = TaskOutcome::Failed(
            ExecutionCode::kInternal, "子任务流发起异常：" + std::string(error.what()),
            execution_contract::ExecutionFact::kNotStarted
        );
        if (call) {
            call->Complete(std::move(failure));
        } else if (done) {
            Deliver(std::move(done), std::move(failure));
        }
        return {};
    }
}

std::variant<TaskStreamContract, TaskReport> TaskInvocationClient::OpenChildStream(
    execution_contract::ChildCallMetadata metadata, const std::string& expectedInstanceId, TaskRelay::Session& relay,
    TaskStreamChildRequest child
)
{
    const auto rejected = [](ExecutionCode code, std::string message,
                             execution_contract::ExecutionFact fact = execution_contract::ExecutionFact::kNotStarted) {
        return TaskReport{execution_contract::ExecutionFailure{code, {}, std::nullopt, fact}, std::move(message)};
    };
    try {
        if (!m_state->binding.invokeChildStream) {
            return rejected(ExecutionCode::kUnavailable, "子调用流方法未装配");
        }
        struct Handshake
        {
            State::Permit permit;
            workflow::v10::ChildTaskHeader request;
            workflow::v10::ChildTaskResponse response;
            brpc::Controller controller;
        } call;
        call.permit.state = m_state;
        const auto startedAt = std::chrono::steady_clock::now();
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(child.request.deadline - startedAt).count();
        if (remaining <= 0) {
            return rejected(ExecutionCode::kTimeout, "子调用中转发起前已超期");
        }
        metadata.call.remainingTimeout =
            static_cast<std::uint64_t>(std::min(remaining, static_cast<std::int64_t>(m_state->timeout)));
        metadata.requesterInstanceId = m_state->callerInstanceId;
        protocol::v10::WriteChildMetadata(metadata, expectedInstanceId, &call.request);

        call.controller.set_timeout_ms(static_cast<int>(metadata.call.remainingTimeout));
        call.controller.set_max_retry(0);
        call.controller.set_backup_request_ms(-1);
        if (!m_state->Track(call.permit, call.controller.call_id()) || !relay.Bind(call.controller)) {
            return rejected(ExecutionCode::kUnavailable, "子调用流已关闭或重复绑定");
        }
        m_state->channel.CallMethod(
            m_state->binding.invokeChildStream, &call.controller, &call.request, &call.response, nullptr
        );
        if (call.controller.Failed()) {
            return rejected(
                ExecutionCode::kTransportFailure, "子调用中转握手失败：" + call.controller.ErrorText(),
                execution_contract::ExecutionFact::kMayContinue
            );
        }
        if (call.response.has_selected() == call.response.has_error()) {
            return rejected(
                ExecutionCode::kTransportFailure, "子调用握手响应结果组合或版本无效",
                execution_contract::ExecutionFact::kMayContinue
            );
        }
        if (call.response.has_error()) {
            task::v10::DeliveryOutcome encoded;

            encoded.set_request_id(metadata.call.requestId);
            *encoded.mutable_error() = call.response.error();
            auto failure = protocol::v10::ReadTaskReport(
                std::move(encoded), metadata.call.requestId, metadata.call.selection, {}, metadata.call.maxResultSize
            );
            return TaskReport{
                std::get<execution_contract::ExecutionFailure>(std::move(failure.value)), std::move(failure.message)
            };
        }
        const auto& selected = call.response.selected();
        const auto outputEncoding = protocol::v10::ReadPayloadEncoding(selected.output_encoding());
        const auto inputEncoding = protocol::v10::ReadPayloadEncoding(selected.input_encoding());
        const PluginSelection selection{
            {selected.target().plugin_id(), selected.target().exact_version(), selected.target().package_digest()},
            selected.target().operation()
        };
        if (!outputEncoding || !inputEncoding || ValidatePluginRelease(selection.release) ||
            selection.release.pluginId != child.requestedSelection.release.pluginId ||
            selection.operation != child.requestedSelection.operation ||
            (!child.requestedSelection.release.version.empty() &&
             selection.release.version != child.requestedSelection.release.version) ||
            (!child.requestedSelection.release.packageDigest.empty() &&
             selection.release.packageDigest != child.requestedSelection.release.packageDigest) ||
            (child.inputEncoding && *inputEncoding != *child.inputEncoding) ||
            !IsValidUuid(selected.plugin_instance_id()) || selected.remaining_timeout() == 0 ||
            selected.remaining_timeout() > metadata.call.remainingTimeout) {
            return rejected(
                ExecutionCode::kTransportFailure, "子调用握手缺少有效输出选择或扩大了期限",
                execution_contract::ExecutionFact::kMayContinue
            );
        }
        TaskStreamContract contract;
        contract.request = std::move(child.request);
        // 返回的剩余期限必须扣除本次本跳耗时，不能刷新为新的执行窗口。
        contract.request.deadline =
            std::min(contract.request.deadline, startedAt + std::chrono::milliseconds(selected.remaining_timeout()));
        if (std::chrono::steady_clock::now() >= contract.request.deadline) {
            return rejected(
                ExecutionCode::kTimeout, "子调用握手完成前冻结期限已到", execution_contract::ExecutionFact::kMayContinue
            );
        }
        contract.selection = selection;
        contract.inputEncoding = *inputEncoding;
        contract.outputEncoding = *outputEncoding;
        contract.pluginInstanceId = selected.plugin_instance_id();
        return contract;
    } catch (const std::exception& error) {
        return rejected(
            ExecutionCode::kInternal, "子调用中转握手异常：" + std::string(error.what()),
            execution_contract::ExecutionFact::kMayContinue
        );
    }
}

void TaskInvocationClient::CloseInvocations()
{
    m_state->Close(State::AdmissionPhase::kInvocationsClosed);
}

void TaskInvocationClient::Close()
{
    m_state->Close(State::AdmissionPhase::kClosed);
}

bool TaskInvocationClient::Report(
    const execution_contract::ExecutionState& state, const std::string& expectedInstanceId
) const
{
    return m_state->Report(state, expectedInstanceId);
}

bool TaskInvocationClient::CancelChild(
    const std::string& caller, const std::string& requestId, const std::string& expectedInstanceId,
    const std::string& callerPluginInstanceId
) const
{
    return m_state->CancelChild(caller, requestId, expectedInstanceId, callerPluginInstanceId);
}

std::optional<ExecutionOutcome> TaskInvocationClient::ConfirmTaskBinding(
    execution_contract::ExecutionAuthorization& invocation, const std::string& expectedInstanceId
)
{
    return Confirm(invocation, expectedInstanceId, false);
}
std::optional<ExecutionOutcome> TaskInvocationClient::ClaimExecution(
    execution_contract::ExecutionAuthorization& invocation, const std::string& expectedInstanceId
)
{
    return Confirm(invocation, expectedInstanceId, true);
}
std::optional<ExecutionOutcome> TaskInvocationClient::Confirm(
    execution_contract::ExecutionAuthorization& invocation, const std::string& expectedInstanceId, bool claimExecution
)
{
    const auto startedAt = std::chrono::steady_clock::now();
    if (invocation.binding.taskId.empty()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行确认缺少唯一 taskId");
    }
    const auto call = std::make_shared<State::Authorization>();
    call->permit.state = m_state;
    invocation.requesterInstanceId = m_state->callerInstanceId;
    const google::protobuf::MethodDescriptor* method = nullptr;
    std::string receiver;
    std::string requester;
    if (claimExecution) {
        method = m_state->binding.claimExecution;
        receiver = invocation.binding.nodeInstanceId;
        requester = invocation.binding.pluginInstanceId;
    } else {
        method = m_state->binding.confirmTaskBinding;
        receiver = invocation.binding.controlInstanceId;
        requester = invocation.binding.nodeInstanceId;
    }
    if (!method || receiver != expectedInstanceId || requester != m_state->callerInstanceId) {
        return ExecutionOutcome::Rejected(ExecutionCode::kInstanceMismatch, "任务确认端口或本跳实例不符");
    }
    protocol::v10::WriteStreamAuthorization(invocation, expectedInstanceId, &call->request);
    call->controller.set_timeout_ms(
        static_cast<int>(std::min(invocation.remainingTimeout, static_cast<std::uint64_t>(m_state->timeout)))
    );
    call->controller.set_max_retry(0);
    if (!m_state->Track(call->permit, call->controller.call_id())) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "执行确认客户端已关闭");
    }
    m_state->channel.CallMethod(method, &call->controller, &call->request, &call->response, nullptr);
    if (call->controller.Failed()) {
        if (m_state->binding.queryTaskDelivery) {
            const auto elapsed =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt)
                    .count();
            if (elapsed >= static_cast<std::int64_t>(invocation.remainingTimeout)) {
                return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "执行授权响应丢失时原调用期限已到");
            }
            State::AuthorizationQuery query;
            query.permit.state = m_state;

            query.request.set_task_id(invocation.binding.taskId);
            query.request.set_plugin_instance_id(m_state->callerInstanceId);
            query.request.set_expected_node_instance_id(expectedInstanceId);
            const auto remaining = invocation.remainingTimeout - static_cast<std::uint64_t>(elapsed);
            query.controller.set_timeout_ms(static_cast<int>(
                std::min(remaining, static_cast<std::uint64_t>(std::min(m_state->timeout, kControlTimeoutMs)))
            ));
            if (!m_state->Track(query.permit, query.controller.call_id())) {
                return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "授权确认查询已停止");
            }
            m_state->channel.CallMethod(
                m_state->binding.queryTaskDelivery, &query.controller, &query.request, &query.response, nullptr
            );
            execution_contract::ExecutionFailure queryFailure;
            std::string queryMessage;
            const auto delivery =
                query.controller.Failed()
                    ? std::nullopt
                    : protocol::v10::ReadTaskDeliveryResponse(query.response, queryFailure, queryMessage);
            if (!query.controller.Failed() && !delivery) {
                return ExecutionOutcome{std::move(queryFailure), std::move(queryMessage)};
            }
            if (delivery && *delivery == task::v10::AUTHORIZED) {
                const auto totalElapsed =
                    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt)
                        .count();
                if (totalElapsed >= static_cast<std::int64_t>(invocation.remainingTimeout)) {
                    return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "查询原执行授权期间调用期限已到");
                }
                invocation.remainingTimeout -= static_cast<std::uint64_t>(totalElapsed);
                return std::nullopt;
            }
        }
        return ExecutionOutcome::Failed(
            ExecutionCode::kTransportFailure, "执行确认 RPC 失败：" + call->controller.ErrorText()
        );
    }
    if (call->response.has_remaining_timeout() == call->response.has_error()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, "执行确认响应协议或互斥结果非法");
    }
    if (call->response.has_remaining_timeout()) {
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt).count();
        const auto allowed = std::min(invocation.remainingTimeout, call->response.remaining_timeout());
        if (allowed <= static_cast<std::uint64_t>(elapsed)) {
            return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "执行确认返回前绑定期限已到");
        }
        // 无跨机器时钟假设；保守扣除本次确认往返，不能把返回的剩余值刷新为新期限。
        invocation.remainingTimeout = allowed - static_cast<std::uint64_t>(elapsed);
        return std::nullopt;
    }
    task::v10::DeliveryOutcome failed;

    failed.set_request_id(invocation.requestId);
    *failed.mutable_error() = call->response.error();
    auto rejected =
        protocol::v10::ReadTaskReport(failed, invocation.requestId, invocation.selection, {}, invocation.maxResultSize);
    return ExecutionOutcome{
        std::get<execution_contract::ExecutionFailure>(std::move(rejected.value)), std::move(rejected.message)
    };
}

std::size_t TaskInvocationClient::ActiveCalls() const
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    return m_state->calls.size();
}
bool TaskInvocationClient::WaitDrained(std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(m_state->mutex);
    return m_state->condition.wait_for(lock, timeout, [this] { return m_state->calls.empty(); });
}
}  // namespace dcp

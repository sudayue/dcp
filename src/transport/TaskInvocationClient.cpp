
#include "TaskInvocationClient.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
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
    const auto checkActivity = [&](const google::protobuf::MethodDescriptor* method, const char* name) {
        return check(
            method, name, task::v13::ExecutionActivityRequest::descriptor(),
            task::v13::ExecutionActivityResponse::descriptor()
        );
    };
    if ((binding.claimExecution &&
         (!checkActivity(binding.acquireActivity, "dcp.task.v13.PluginTaskService.AcquireExecutionActivity") ||
          !checkActivity(binding.queryActivity, "dcp.task.v13.PluginTaskService.QueryExecutionActivity") ||
          !checkActivity(binding.releaseActivity, "dcp.task.v13.PluginTaskService.ReleaseExecutionActivity"))) ||
        (binding.confirmTaskBinding && (binding.acquireActivity || binding.queryActivity || binding.releaseActivity))) {
        throw std::invalid_argument("活动许可 RPC 方法所属服务或消息合同不匹配");
    }
    const auto* header = task::v13::TaskAssignment::descriptor();
    const auto* response = task::v13::BoundTaskResponse::descriptor();
    if ((binding.confirmTaskBinding &&
         !check(binding.confirmTaskBinding, "dcp.task.v13.TaskControlService.ConfirmTaskBinding", header, response)) ||
        (binding.claimExecution && !check(
                                       binding.claimExecution, "dcp.task.v13.PluginTaskService.ClaimExecution",
                                       task::v13::TaskReference::descriptor(), response
                                   )) ||
        !check(
            binding.reportExecutionState, "dcp.execution.v13.ExecutionReportService.ReportExecutionState",
            execution::v13::ExecutionStateReport::descriptor(), execution::v13::ExecutionControlResponse::descriptor()
        ) ||
        !check(
            binding.cancelChild, "dcp.workflow.v13.WorkflowService.CancelChild",
            workflow::v13::CancelChildRequest::descriptor(), execution::v13::ExecutionControlResponse::descriptor()
        ) ||
        !check(
            binding.invokeChildStream, "dcp.workflow.v13.WorkflowService.InvokeChildStream",
            workflow::v13::ChildTaskHeader::descriptor(), workflow::v13::ChildTaskResponse::descriptor()
        ) ||
        (binding.queryTaskDelivery &&
         (!binding.claimExecution ||
          !check(
              binding.queryTaskDelivery, "dcp.task.v13.PluginTaskService.QueryTaskDelivery",
              task::v13::QueryTaskDeliveryRequest::descriptor(), task::v13::QueryTaskDeliveryResponse::descriptor()
          )))) {
        throw std::invalid_argument("任务 RPC 方法所属服务或消息合同不匹配");
    }
}

void Deliver(const TaskDone& done, TaskOutcome outcome) noexcept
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

    template <typename Request, typename Response>
    struct RpcCall
    {
        // 请求、响应及 Controller 先销毁，最后归还覆盖真实 RPC 尾部的许可。
        Permit permit;
        Request request;
        Response response;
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

    State(const std::string& endpoint, TaskRpcBinding selectedBinding, std::string caller, int timeout)
        : binding(selectedBinding)
        , timeout(timeout)
        , callerInstanceId(std::move(caller))
    {
        if (!IsValidUuid(callerInstanceId)) {
            throw std::invalid_argument("任务客户端调用实例必须为有效 UUID");
        }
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

    execution_contract::ExecutionActivityResult ActivityCall(
        const execution_contract::ExecutionActivityRequest& request, const google::protobuf::MethodDescriptor* method,
        CallKind kind
    )
    {
        using execution_contract::ExecutionActivityPhase;
        using execution_contract::ExecutionActivityState;
        const auto failure = [](ExecutionCode code, std::string message,
                                execution_contract::ExecutionFact fact =
                                    execution_contract::ExecutionFact::kUnspecified) {
            return execution_contract::ExecutionActivityError{
                execution_contract::ExecutionFailure::Create(code, {}, std::nullopt, fact), std::move(message)
            };
        };
        if (!method || request.sequence == 0 || request.execution.taskId.empty() ||
            request.execution.nodeInstanceId.empty() || request.execution.pluginInstanceId != callerInstanceId) {
            return failure(
                ExecutionCode::kInvalidArgument, "活动许可端口、任务引用或序号非法",
                execution_contract::ExecutionFact::kNotStarted
            );
        }
        RpcCall<task::v13::ExecutionActivityRequest, task::v13::ExecutionActivityResponse> call;
        call.permit.state = shared_from_this();
        auto* execution = call.request.mutable_execution();
        execution->set_task_id(request.execution.taskId);
        execution->set_plugin_instance_id(request.execution.pluginInstanceId);
        execution->set_expected_node_instance_id(request.execution.nodeInstanceId);
        call.request.set_sequence(request.sequence);
        call.controller.set_timeout_ms(std::min(timeout, kControlTimeoutMs));
        call.controller.set_max_retry(0);
        if (!Track(call.permit, call.controller.call_id(), kind)) {
            return failure(ExecutionCode::kUnavailable, "活动许可通信已关闭");
        }
        channel.CallMethod(method, &call.controller, &call.request, &call.response, nullptr);
        if (call.controller.Failed()) {
            if (method != binding.queryActivity) {
                // 原请求仍覆盖发起尾部，恢复查询完成后才允许整体排空。
                return ActivityCall(request, binding.queryActivity, CallKind::kControl);
            }
            return failure(ExecutionCode::kTransportFailure, "活动许可 RPC 失败：" + call.controller.ErrorText());
        }
        if (call.response.has_state() == call.response.has_error()) {
            return failure(ExecutionCode::kInternal, "活动许可响应分支非法");
        }
        if (call.response.has_error()) {
            execution_contract::ExecutionFailure decodedFailure;
            std::string message;
            if (!protocol::v13::ReadExecutionError(call.response.error(), decodedFailure, message)) {
                return failure(ExecutionCode::kInternal, "活动许可错误响应非法");
            }
            return execution_contract::ExecutionActivityError{std::move(decodedFailure), std::move(message)};
        }
        const auto& state = call.response.state();
        if (state.sequence() != request.sequence) {
            return failure(ExecutionCode::kInternal, "活动许可响应序号不匹配");
        }
        switch (state.phase()) {
            case task::v13::ExecutionActivityState::WAITING:
                return ExecutionActivityState{request.sequence, ExecutionActivityPhase::kWaiting};
            case task::v13::ExecutionActivityState::ACQUIRED:
                return ExecutionActivityState{request.sequence, ExecutionActivityPhase::kAcquired};
            case task::v13::ExecutionActivityState::RELEASED:
                return ExecutionActivityState{request.sequence, ExecutionActivityPhase::kReleased};
            default:
                return failure(ExecutionCode::kInternal, "活动许可响应阶段未知");
        }
    }

    bool Report(const execution_contract::ExecutionState& state, const std::string& expectedInstanceId)
    {
        RpcCall<execution::v13::ExecutionStateReport, execution::v13::ExecutionControlResponse> call;
        call.permit.state = shared_from_this();
        protocol::v13::WriteExecutionState(state, call.request.mutable_state());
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
        RpcCall<workflow::v13::CancelChildRequest, execution::v13::ExecutionControlResponse> call;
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

    const TaskRpcBinding binding;
    const int timeout;
    const std::string callerInstanceId;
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
    : m_state(std::make_shared<State>(endpoint, binding, std::move(callerInstanceId), timeout))
{
}

TaskInvocationClient::~TaskInvocationClient()
{
    Close();
}

std::function<void()> TaskInvocationClient::InvokeTaskAsync(
    TaskStreamChildRequest child, payload::Payload input, TaskStream& streams, TaskPayloadReceiverFactory receiveResult,
    TaskDone done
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
        const auto deadline = child.request.deadline;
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
        TaskStreamSourceCallbacks callbacks;
        callbacks.receiveResult = std::move(receiveResult);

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
        const auto caller = child.caller;
        const auto requestId = child.request.requestId;
        auto session = streams.Invoke(
            std::move(channel), m_state->callerInstanceId, std::move(child), std::move(input), std::move(callbacks)
        );
        call->Attach(session);
        if (!session) {
            return {};
        }
        return [session, state = m_state, caller, requestId] {
            try {
                state->CancelChild(caller.taskId, requestId, caller.nodeInstanceId, caller.pluginInstanceId);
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
    TaskStreamChildRequest child, TaskRelay::Session& relay
)
{
    const auto rejected = [](ExecutionCode code, std::string message,
                             execution_contract::ExecutionFact fact = execution_contract::ExecutionFact::kNotStarted) {
        return TaskReport{execution_contract::ExecutionFailure{code, {}, std::nullopt, fact}, std::move(message)};
    };
    try {
        State::RpcCall<workflow::v13::ChildTaskHeader, workflow::v13::ChildTaskResponse> call;
        call.permit.state = m_state;
        const auto startedAt = std::chrono::steady_clock::now();
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(child.request.deadline - startedAt).count();
        if (remaining <= 0) {
            return rejected(ExecutionCode::kTimeout, "子调用中转发起前已超期");
        }
        const auto rpcTimeout = std::min(remaining, static_cast<std::int64_t>(m_state->timeout));

        protocol::v13::WriteChildMetadata(child, m_state->callerInstanceId, child.controlInstanceId, &call.request);

        call.controller.set_timeout_ms(static_cast<int>(rpcTimeout));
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
            execution_contract::ExecutionFailure failure;
            std::string message;
            if (!protocol::v13::ReadExecutionError(call.response.error(), failure, message)) {
                return rejected(
                    ExecutionCode::kInstanceMismatch, "子调用握手错误分支非法",
                    execution_contract::ExecutionFact::kMayContinue
                );
            }
            return TaskReport{std::move(failure), std::move(message)};
        }
        return protocol::v13::ReadSelectedOperation(
            call.response.selected(), child, startedAt, std::chrono::steady_clock::now(),
            call.request.remaining_timeout()
        );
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
    const execution_contract::ExecutionAssignment& invocation, std::chrono::steady_clock::time_point& deadline
)
{
    const auto startedAt = std::chrono::steady_clock::now();
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - startedAt).count();
    if (remaining <= 0) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "绑定确认发起前期限已到");
    }
    if (!m_state->binding.confirmTaskBinding || invocation.binding.nodeInstanceId != m_state->callerInstanceId) {
        return ExecutionOutcome::Rejected(ExecutionCode::kInstanceMismatch, "绑定确认端口或实例不符");
    }
    auto call = std::make_shared<State::RpcCall<task::v13::TaskAssignment, task::v13::BoundTaskResponse>>();
    call->permit.state = m_state;
    protocol::v13::WriteAssignment(invocation, deadline, &call->request);
    const auto rpcTimeoutMs =
        static_cast<int>(std::min(static_cast<std::uint64_t>(remaining), static_cast<std::uint64_t>(m_state->timeout)));
    call->controller.set_timeout_ms(rpcTimeoutMs);
    call->controller.set_max_retry(0);
    if (!m_state->Track(call->permit, call->controller.call_id())) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "绑定确认客户端已关闭");
    }
    m_state->channel.CallMethod(
        m_state->binding.confirmTaskBinding, &call->controller, &call->request, &call->response, nullptr
    );
    if (call->controller.Failed()) {
        return ExecutionOutcome::Failed(
            ExecutionCode::kTransportFailure, "绑定确认 RPC 失败：" + call->controller.ErrorText()
        );
    }
    if (call->response.has_remaining_timeout() == call->response.has_error()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, "绑定确认响应分支非法");
    }
    if (call->response.has_error()) {
        execution_contract::ExecutionFailure failure;
        std::string message;
        if (!protocol::v13::ReadExecutionError(call->response.error(), failure, message)) {
            return ExecutionOutcome::Failed(ExecutionCode::kInternal, "绑定确认错误非法");
        }
        return ExecutionOutcome{std::move(failure), std::move(message)};
    }
    deadline = TightenTaskDeadline(deadline, startedAt, call->response.remaining_timeout());
    if (std::chrono::steady_clock::now() >= deadline) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "绑定确认返回前期限已到");
    }
    return std::nullopt;
}

std::optional<ExecutionOutcome> TaskInvocationClient::ClaimExecution(
    const execution_contract::ExecutionReference& reference, std::chrono::steady_clock::time_point& deadline
)
{
    const auto startedAt = std::chrono::steady_clock::now();
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - startedAt).count();
    if (!m_state->binding.claimExecution || reference.pluginInstanceId != m_state->callerInstanceId) {
        return ExecutionOutcome::Rejected(ExecutionCode::kInstanceMismatch, "执行权领取端口或任务引用不符");
    }
    if (remaining <= 0) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "领取执行权前期限已到");
    }
    auto call = std::make_shared<State::RpcCall<task::v13::TaskReference, task::v13::BoundTaskResponse>>();
    call->permit.state = m_state;
    call->request.set_task_id(reference.taskId);
    call->request.set_plugin_instance_id(reference.pluginInstanceId);
    call->request.set_expected_node_instance_id(reference.nodeInstanceId);
    const auto rpcTimeoutMs = static_cast<int>(std::min(remaining, static_cast<std::int64_t>(m_state->timeout)));
    call->controller.set_timeout_ms(rpcTimeoutMs);
    call->controller.set_max_retry(0);
    if (!m_state->Track(call->permit, call->controller.call_id())) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "执行权领取客户端已关闭");
    }
    m_state->channel.CallMethod(
        m_state->binding.claimExecution, &call->controller, &call->request, &call->response, nullptr
    );
    if (call->controller.Failed()) {
        const auto recoveryFailure = [] {
            return ExecutionOutcome::Failed(ExecutionCode::kTransportFailure, "执行权领取响应丢失且未确认原授权");
        };
        if (!m_state->binding.queryTaskDelivery || std::chrono::steady_clock::now() >= deadline) {
            return recoveryFailure();
        }
        // 查询消息和许可先销毁，再统一建立恢复失败结果；保留原资源收尾边界。
        {
            State::RpcCall<task::v13::QueryTaskDeliveryRequest, task::v13::QueryTaskDeliveryResponse> query;
            query.permit.state = m_state;
            query.request.set_task_id(reference.taskId);
            query.request.set_plugin_instance_id(reference.pluginInstanceId);
            query.request.set_expected_node_instance_id(reference.nodeInstanceId);
            const auto remainingQueryMs =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now())
                    .count();
            const auto controlTimeoutMs = static_cast<std::int64_t>(std::min(m_state->timeout, kControlTimeoutMs));
            const auto queryTimeoutMs =
                static_cast<int>(std::max<std::int64_t>(1, std::min(remainingQueryMs, controlTimeoutMs)));
            query.controller.set_timeout_ms(queryTimeoutMs);
            if (!m_state->Track(query.permit, query.controller.call_id())) {
                return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "授权确认查询已停止");
            }
            m_state->channel.CallMethod(
                m_state->binding.queryTaskDelivery, &query.controller, &query.request, &query.response, nullptr
            );
            if (!query.controller.Failed()) {
                auto response = protocol::v13::ReadTaskDeliveryResponse(query.response);
                if (auto* failure = std::get_if<TaskReport>(&response)) {
                    return ExecutionOutcome{
                        std::get<execution_contract::ExecutionFailure>(std::move(failure->value)),
                        std::move(failure->message)
                    };
                }
                const auto state = std::get<task::v13::TaskDeliveryState>(response);
                if (state == task::v13::AUTHORIZED && std::chrono::steady_clock::now() < deadline) {
                    return std::nullopt;
                }
            }
        }
        return recoveryFailure();
    }
    if (call->response.has_remaining_timeout() == call->response.has_error()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, "执行权领取响应分支非法");
    }
    if (call->response.has_error()) {
        execution_contract::ExecutionFailure failure;
        std::string message;
        if (!protocol::v13::ReadExecutionError(call->response.error(), failure, message)) {
            return ExecutionOutcome::Failed(ExecutionCode::kInternal, "执行权领取错误非法");
        }
        return ExecutionOutcome{std::move(failure), std::move(message)};
    }
    deadline = TightenTaskDeadline(deadline, startedAt, call->response.remaining_timeout());
    if (std::chrono::steady_clock::now() >= deadline) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "执行权领取返回前原期限已到");
    }
    return std::nullopt;
}

execution_contract::ExecutionActivityResult TaskInvocationClient::AcquireActivity(
    const execution_contract::ExecutionActivityRequest& request
)
{
    return m_state->ActivityCall(request, m_state->binding.acquireActivity, State::CallKind::kInvocation);
}

execution_contract::ExecutionActivityResult TaskInvocationClient::QueryActivity(
    const execution_contract::ExecutionActivityRequest& request
)
{
    return m_state->ActivityCall(request, m_state->binding.queryActivity, State::CallKind::kControl);
}

execution_contract::ExecutionActivityResult TaskInvocationClient::ReleaseActivity(
    const execution_contract::ExecutionActivityRequest& request
)
{
    return m_state->ActivityCall(request, m_state->binding.releaseActivity, State::CallKind::kControl);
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

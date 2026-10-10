
#include "TaskInvocationClient.h"

#include <algorithm>
#include <condition_variable>
#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <google/protobuf/descriptor.h>

#include "ExecutionV5Codec.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "infra/net/Endpoint.h"
#include "task_v5.pb.h"

namespace dcp {
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::ChildDone;
using execution_contract::ChildOutcome;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionInvocation;
using execution_contract::ExecutionOutcome;
constexpr int kControlTimeoutMs = 200;

void ValidateTaskRpcBinding(const TaskRpcBinding& binding)
{
    const auto check = [](const google::protobuf::MethodDescriptor* method, const char* name,
                          const google::protobuf::Descriptor* input, const google::protobuf::Descriptor* output) {
        return method && method->name() == name && method->input_type() == input && method->output_type() == output;
    };
    if (!check(
            binding.invokeChild, "InvokeChild", task::v5::InvokeChildRequest::descriptor(),
            task::v5::InvokeChildResponse::descriptor()
        ) ||
        !check(
            binding.authorizeExecution, "AuthorizeExecution", task::v5::AuthorizeExecutionRequest::descriptor(),
            task::v5::AuthorizeExecutionResponse::descriptor()
        ) ||
        !check(
            binding.reportExecutionState, "ReportExecutionState", execution::v5::ExecutionStateReport::descriptor(),
            execution::v5::ExecutionControlResponse::descriptor()
        ) ||
        !check(
            binding.cancelChild, "CancelChild", task::v5::CancelChildRequest::descriptor(),
            execution::v5::ExecutionControlResponse::descriptor()
        )) {
        throw std::invalid_argument("任务 RPC 绑定缺少方法、实例规则或消息合同不匹配");
    }
    const auto* service = binding.invokeChild->service();
    if (binding.authorizeExecution->service() != service || binding.reportExecutionState->service() != service ||
        binding.cancelChild->service() != service) {
        throw std::invalid_argument("任务 RPC 方法必须来自同一个服务");
    }
}

void Deliver(ChildDone done, ChildOutcome outcome) noexcept
{
    try {
        done(std::move(outcome));
    } catch (...) {
        ERRLOG("子调用 RPC 完成通知异常");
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
        brpc::CallId callId;
        CallKind kind;
    };
    struct Call;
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

    struct Call
    {
        // Permit 最后析构：请求、控制器、回调和响应释放后才证明传输尾部排空。
        Permit permit;
        task::v5::InvokeChildRequest request;
        task::v5::InvokeChildResponse response;
        brpc::Controller controller;
        brpc::CallId callId{};
        PluginSelection selection;
        std::size_t maxResultBytes = 0;
        ChildDone done;

        void Complete() noexcept
        {
            try {
                if (controller.Failed()) {
                    Deliver(
                        std::move(done), {ExecutionOutcome::Failed(
                                             ExecutionCode::kTransportFailure,
                                             "子调用 RPC 失败：" + controller.ErrorText(), {}, std::nullopt, true
                                         )}
                    );
                    return;
                }
                PluginDescriptor descriptor;
                PayloadSchema output;
                std::string error;
                if (response.execution().has_result()) {
                    auto selected = protocol::v5::ReadDescriptor(response.selected_plugin(), error);
                    if (!selected || !MatchesPlugin(*selected, selection) ||
                        !IsValidUuid(response.selected_plugin_instance_id())) {
                        Deliver(
                            std::move(done), {ExecutionOutcome::Failed(
                                                 ExecutionCode::kInstanceMismatch, "子调用返回无效固定合同：" + error,
                                                 {}, std::nullopt, true
                                             )}
                        );
                        return;
                    }
                    output = FindPluginOperation(*selected, selection.operation)->output;
                    descriptor = std::move(*selected);
                }
                auto outcome = protocol::v5::ReadOutcome(
                    std::move(*response.mutable_execution()), request.request_id(), selection, output, maxResultBytes
                );
                const auto instanceId = response.selected_plugin_instance_id();
                if (const auto* success = std::get_if<ExecutionSuccess>(&outcome.value)) {
                    const auto& receipt = success->receipt;
                    if (!receipt || receipt->pluginInstanceId != instanceId) {
                        outcome = ExecutionOutcome::Failed(
                            ExecutionCode::kInstanceMismatch, "子调用实际回执与固定实例不符", {}, std::nullopt, true
                        );
                    }
                }
                Deliver(std::move(done), {std::move(outcome), std::move(descriptor), instanceId});
            } catch (...) {
                if (done) {
                    Deliver(
                        std::move(done), {ExecutionOutcome::Failed(
                                             ExecutionCode::kInternal, "子调用响应转换异常", {}, std::nullopt, true
                                         )}
                    );
                }
            }
        }
    };

    struct Authorization
    {
        Permit permit;
        task::v5::AuthorizeExecutionRequest request;
        task::v5::AuthorizeExecutionResponse response;
        brpc::Controller controller;
    };

    template <typename Request>
    struct ControlCall
    {
        // 同步控制 RPC 也拥有完整请求与尾部；Permit 最后归还。
        Permit permit;
        Request request;
        execution::v5::ExecutionControlResponse response;
        brpc::Controller controller;
    };

    bool Track(Permit& permit, brpc::CallId callId, CallKind kind = CallKind::kInvocation)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (phase == AdmissionPhase::kClosed ||
            (phase == AdmissionPhase::kInvocationsClosed && kind == CallKind::kInvocation)) {
            return false;
        }
        const auto key = ++sequence;
        calls.emplace(key, CallEntry{callId, kind});
        permit.key = key;
        return true;
    }

    State(const std::string& endpoint, TaskRpcBinding selectedBinding, int timeout)
        : binding(std::move(selectedBinding))
        , timeoutMs(timeout)
    {
        net::RequireFixed("子调用 endpoint", endpoint);
        ValidateTaskRpcBinding(binding);
        if (timeoutMs <= 0) {
            throw std::invalid_argument("子调用超时必须大于零");
        }
        brpc::ChannelOptions options;
        options.protocol = "baidu_std";
        options.connect_timeout_ms = std::min(timeoutMs, 3000);
        options.timeout_ms = timeoutMs;
        options.max_retry = 0;
        options.backup_request_ms = -1;
        if (channel.Init(endpoint.c_str(), &options) != 0) {
            throw std::runtime_error("无法初始化子调用 Channel");
        }
    }

    bool Report(const execution_contract::ExecutionState& state, const std::string& expectedInstanceId)
    {
        ControlCall<execution::v5::ExecutionStateReport> call;
        call.permit.state = shared_from_this();
        protocol::v5::WriteExecutionState(state, call.request.mutable_state());
        call.request.set_reporter_instance_id(callerInstanceId);
        call.request.set_protocol_version(protocol::v5::kExecutionProtocolVersion);
        call.request.set_expected_instance_id(expectedInstanceId);
        // 沿用退出控制的短期限，不能继承业务执行的长超时。
        call.controller.set_timeout_ms(std::min(timeoutMs, kControlTimeoutMs));
        if (!Track(call.permit, call.controller.call_id(), CallKind::kControl)) {
            return false;
        }
        channel.CallMethod(binding.reportExecutionState, &call.controller, &call.request, &call.response, nullptr);
        return !call.controller.Failed() &&
               call.response.protocol_version() == protocol::v5::kExecutionProtocolVersion && call.response.accepted();
    }

    bool CancelChild(
        const std::string& caller, const std::string& requestId, const std::string& expectedInstanceId,
        const std::string& callerPluginInstanceId
    )
    {
        ControlCall<task::v5::CancelChildRequest> call;
        call.permit.state = shared_from_this();
        call.request.set_caller_task_id(caller);
        call.request.set_requester_instance_id(callerInstanceId);
        call.request.set_caller_plugin_instance_id(callerPluginInstanceId);
        call.request.set_child_request_id(requestId);
        call.request.set_expected_instance_id(expectedInstanceId);
        call.request.set_protocol_version(protocol::v5::kExecutionProtocolVersion);
        call.controller.set_timeout_ms(std::min(timeoutMs, kControlTimeoutMs));
        if (!Track(call.permit, call.controller.call_id(), CallKind::kControl)) {
            return false;
        }
        channel.CallMethod(binding.cancelChild, &call.controller, &call.request, &call.response, nullptr);
        return !call.controller.Failed() &&
               call.response.protocol_version() == protocol::v5::kExecutionProtocolVersion && call.response.accepted();
    }

    void Close(AdmissionPhase requestedPhase)
    {
        std::vector<brpc::CallId> pending;
        {
            std::lock_guard<std::mutex> lock(mutex);
            phase = std::max(phase, requestedPhase);
            for (const auto& [key, entry] : calls) {
                (void)key;
                if (phase == AdmissionPhase::kClosed || entry.kind == CallKind::kInvocation) {
                    pending.push_back(entry.callId);
                }
            }
        }
        for (const auto callId : pending) {
            brpc::StartCancel(callId);
        }
    }

    TaskRpcBinding binding;
    int timeoutMs;
    std::string endpoint;
    std::string callerInstanceId;
    brpc::Channel channel;
    std::mutex mutex;
    std::condition_variable condition;
    // CallId 自带代次；Close 不借用 Controller，已退出旧调用的取消不会落到新调用。
    std::map<std::uint64_t, CallEntry> calls;
    std::uint64_t sequence = 0;
    AdmissionPhase phase = AdmissionPhase::kOpen;
};

TaskInvocationClient::TaskInvocationClient(
    std::string endpoint, TaskRpcBinding binding, std::string callerInstanceId, int timeoutMs
)
    : m_state(std::make_shared<State>(endpoint, std::move(binding), timeoutMs))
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

std::function<void()> TaskInvocationClient::InvokeAsync(
    ExecutionInvocation invocation, std::chrono::steady_clock::time_point deadline, ChildDone done,
    const std::string& expectedInstanceId
)
{
    if (!done) {
        throw std::invalid_argument("子调用完成函数不得为空");
    }
    struct Completion final : google::protobuf::Closure
    {
        explicit Completion(std::shared_ptr<State::Call> value)
            : call(std::move(value))
        {
        }
        void Run() override
        {
            const std::unique_ptr<Completion> self(this);
            call->Complete();
        }
        std::shared_ptr<State::Call> call;
    };

    std::shared_ptr<State::Call> call;
    std::unique_ptr<Completion> completion;
    try {
        if (!invocation.callerTaskId || invocation.request.taskId || !invocation.expectedPluginInstanceId.empty()) {
            Deliver(
                std::move(done), {ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "子调用缺少唯一父作用域")}
            );
            return {};
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            Deliver(std::move(done), {ExecutionOutcome::Failed(ExecutionCode::kTimeout, "子调用发起前期限已到")});
            return {};
        }
        const auto timeout = std::min(remaining.count(), static_cast<std::int64_t>(m_state->timeoutMs));
        const std::string expected(expectedInstanceId);
        invocation.requesterInstanceId = m_state->callerInstanceId;
        call = std::make_shared<State::Call>();
        call->permit.state = m_state;
        call->selection = execution_contract::MakePluginSelection(invocation);
        call->maxResultBytes = invocation.maxResultBytes;
        invocation.remainingTimeoutMs = static_cast<std::uint64_t>(timeout);
        protocol::v5::WriteChildInvocation(std::move(invocation), expected, &call->request);
        call->controller.set_timeout_ms(static_cast<int>(timeout));
        call->controller.set_max_retry(0);
        call->callId = call->controller.call_id();
        completion = std::make_unique<Completion>(call);
        if (!m_state->Track(call->permit, call->callId)) {
            Deliver(std::move(done), {ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "子调用客户端已关闭")});
            return {};
        }
        call->done = std::move(done);
    } catch (const std::exception& error) {
        Deliver(
            std::move(done),
            {ExecutionOutcome::Failed(ExecutionCode::kInternal, "子调用发起准备失败：" + std::string(error.what()))}
        );
        return {};
    }
    // 局部 call 与完成闭包共同持有资源，覆盖内联回调后的发起尾部。
    m_state->channel.CallMethod(
        m_state->binding.invokeChild, &call->controller, &call->request, &call->response, completion.release()
    );
    return [call, state = m_state] {
        const auto caller = call->request.caller_task_id();
        try {
            state->CancelChild(
                caller, call->request.request_id(), call->request.expected_instance_id(),
                call->request.caller_plugin_instance_id()
            );
        } catch (...) {
            ERRLOG("子取消报告失败，仍取消本跳通信");
        }
        brpc::StartCancel(call->callId);
    };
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

std::optional<ExecutionOutcome> TaskInvocationClient::AuthorizeExecution(
    ExecutionInvocation& invocation, const std::string& expectedInstanceId
)
{
    const auto startedAt = std::chrono::steady_clock::now();
    if (!invocation.request.taskId || invocation.callerTaskId) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行确认缺少唯一 taskId");
    }
    const auto& taskId = *invocation.request.taskId;
    ExecutionInvocation metadata;
    metadata.target = invocation.target;
    // 只复制授权元数据，不复制或临时持有业务载荷。
    metadata.request = {
        invocation.request.requestId,
        invocation.request.operation,
        {invocation.request.input.SchemaId(),
         invocation.request.input.SchemaVersion(),
         invocation.request.input.Encoding(),
         {}},
        taskId
    };
    metadata.remainingTimeoutMs = invocation.remainingTimeoutMs;
    metadata.maxResultBytes = invocation.maxResultBytes;
    metadata.expectedPluginInstanceId = invocation.expectedPluginInstanceId;
    metadata.request.rootTaskId = invocation.request.rootTaskId;
    metadata.expectedControlInstanceId = invocation.expectedControlInstanceId;
    metadata.expectedNodeInstanceId = invocation.expectedNodeInstanceId;
    const std::string expected(expectedInstanceId);
    const auto call = std::make_shared<State::Authorization>();
    call->permit.state = m_state;
    call->request.set_input_bytes(invocation.request.input.ByteSize());
    call->request.set_requester_instance_id(m_state->callerInstanceId);
    protocol::v5::WriteInvocation(std::move(metadata), expected, call->request.mutable_metadata());
    call->controller.set_timeout_ms(
        static_cast<int>(std::min(invocation.remainingTimeoutMs, static_cast<std::uint64_t>(m_state->timeoutMs)))
    );
    call->controller.set_max_retry(0);
    if (!m_state->Track(call->permit, call->controller.call_id())) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "执行确认客户端已关闭");
    }
    m_state->channel.CallMethod(
        m_state->binding.authorizeExecution, &call->controller, &call->request, &call->response, nullptr
    );
    if (call->controller.Failed()) {
        return ExecutionOutcome::Failed(
            ExecutionCode::kTransportFailure, "执行确认 RPC 失败：" + call->controller.ErrorText()
        );
    }
    if (call->response.protocol_version() != protocol::v5::kExecutionProtocolVersion ||
        call->response.authorized() == call->response.has_error()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, "执行确认响应协议或互斥结果非法");
    }
    if (call->response.authorized()) {
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt).count();
        const auto allowed = std::min(invocation.remainingTimeoutMs, call->response.remaining_timeout_ms());
        if (allowed <= static_cast<std::uint64_t>(elapsed)) {
            return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "执行确认返回前绑定期限已到");
        }
        // 无跨机器时钟假设；保守扣除本次确认往返，不能把返回的剩余值刷新为新期限。
        invocation.remainingTimeoutMs = allowed - static_cast<std::uint64_t>(elapsed);
        return std::nullopt;
    }
    execution::v5::ExecuteResponse failed;
    failed.set_protocol_version(protocol::v5::kExecutionProtocolVersion);
    failed.set_request_id(invocation.request.requestId);
    *failed.mutable_error() = call->response.error();
    return protocol::v5::ReadOutcome(
        std::move(failed), invocation.request.requestId, execution_contract::MakePluginSelection(invocation), {},
        invocation.maxResultBytes
    );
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

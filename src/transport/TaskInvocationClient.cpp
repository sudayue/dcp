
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
#include "task_v8.pb.h"

namespace dcp {
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::BoundExecution;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionDone;
using execution_contract::ExecutionOutcome;
constexpr int kControlTimeoutMs = 200;

void ValidateTaskRpcBinding(const TaskRpcBinding& binding)
{
    const auto check = [](const google::protobuf::MethodDescriptor* method, const char* name,
                          const google::protobuf::Descriptor* input, const google::protobuf::Descriptor* output) {
        return method && method->name() == name && method->input_type() == input && method->output_type() == output;
    };
    if (!check(
            binding.invokeChild, "InvokeChild", task::v8::InvokeChildRequest::descriptor(),
            task::v8::InvokeChildResponse::descriptor()
        ) ||
        !check(
            binding.authorizeExecution, "AuthorizeExecution", task::v8::AuthorizeExecutionRequest::descriptor(),
            task::v8::AuthorizeExecutionResponse::descriptor()
        ) ||
        !check(
            binding.reportExecutionState, "ReportExecutionState", execution::v8::ExecutionStateReport::descriptor(),
            execution::v8::ExecutionControlResponse::descriptor()
        ) ||
        !check(
            binding.cancelChild, "CancelChild", task::v8::CancelChildRequest::descriptor(),
            execution::v8::ExecutionControlResponse::descriptor()
        )) {
        throw std::invalid_argument("任务 RPC 绑定缺少方法、实例规则或消息合同不匹配");
    }
    if (binding.invokeChildStream &&
        !check(
            binding.invokeChildStream, "InvokeChildStream", task_stream::v8::TaskStreamOpenRequest::descriptor(),
            task_stream::v8::TaskStreamOpenResponse::descriptor()
        )) {
        throw std::invalid_argument("子调用流 RPC 绑定消息合同不匹配");
    }
    const auto* service = binding.invokeChild->service();
    if (binding.authorizeExecution->service() != service || binding.reportExecutionState->service() != service ||
        binding.cancelChild->service() != service ||
        (binding.invokeChildStream && binding.invokeChildStream->service() != service)) {
        throw std::invalid_argument("任务 RPC 方法必须来自同一个服务");
    }
}

void Deliver(ExecutionDone done, ExecutionOutcome outcome) noexcept
{
    try {
        done(std::move(outcome));
    } catch (...) {
        ERRLOG("子调用 RPC 完成通知异常");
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
        task::v8::InvokeChildRequest request;
        task::v8::InvokeChildResponse response;
        brpc::Controller controller;
        brpc::CallId callId{};
        PluginSelection selection;
        std::size_t maxResultBytes = 0;
        ExecutionDone done;

        void Complete() noexcept
        {
            try {
                if (controller.Failed()) {
                    Deliver(
                        std::move(done), ExecutionOutcome::Failed(
                                             ExecutionCode::kTransportFailure,
                                             "子调用 RPC 失败：" + controller.ErrorText(), {}, std::nullopt, true
                                         )
                    );
                    return;
                }
                PayloadSchema output;
                if (response.execution().has_result()) {
                    auto selected = protocol::v8::ReadPayloadSchema(response.selected_output_schema());
                    if (!selected) {
                        Deliver(
                            std::move(done),
                            ExecutionOutcome::Failed(
                                ExecutionCode::kInstanceMismatch, "子调用缺少固定输出合同", {}, std::nullopt, true
                            )
                        );
                        return;
                    }
                    output = std::move(*selected);
                }
                auto outcome = protocol::v8::ReadOutcome(
                    std::move(*response.mutable_execution()), request.request_id(), selection, output, maxResultBytes
                );
                Deliver(std::move(done), std::move(outcome));
            } catch (...) {
                if (done) {
                    Deliver(
                        std::move(done),
                        ExecutionOutcome::Failed(ExecutionCode::kInternal, "子调用响应转换异常", {}, std::nullopt, true)
                    );
                }
            }
        }
    };

    struct Authorization
    {
        Permit permit;
        task::v8::AuthorizeExecutionRequest request;
        task::v8::AuthorizeExecutionResponse response;
        brpc::Controller controller;
    };

    template <typename Request>
    struct ControlCall
    {
        // 同步控制 RPC 也拥有完整请求与尾部；Permit 最后归还。
        Permit permit;
        Request request;
        execution::v8::ExecutionControlResponse response;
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
        ControlCall<execution::v8::ExecutionStateReport> call;
        call.permit.state = shared_from_this();
        protocol::v8::WriteExecutionState(state, call.request.mutable_state());
        call.request.set_reporter_instance_id(callerInstanceId);
        call.request.set_protocol_version(protocol::v8::kExecutionProtocolVersion);
        call.request.set_expected_instance_id(expectedInstanceId);
        // 沿用退出控制的短期限，不能继承业务执行的长超时。
        call.controller.set_timeout_ms(std::min(timeoutMs, kControlTimeoutMs));
        if (!Track(call.permit, call.controller.call_id(), CallKind::kControl)) {
            return false;
        }
        channel.CallMethod(binding.reportExecutionState, &call.controller, &call.request, &call.response, nullptr);
        return !call.controller.Failed() &&
               call.response.protocol_version() == protocol::v8::kExecutionProtocolVersion && call.response.accepted();
    }

    bool CancelChild(
        const std::string& caller, const std::string& requestId, const std::string& expectedInstanceId,
        const std::string& callerPluginInstanceId
    )
    {
        ControlCall<task::v8::CancelChildRequest> call;
        call.permit.state = shared_from_this();
        call.request.set_caller_task_id(caller);
        call.request.set_requester_instance_id(callerInstanceId);
        call.request.set_caller_plugin_instance_id(callerPluginInstanceId);
        call.request.set_child_request_id(requestId);
        call.request.set_expected_instance_id(expectedInstanceId);
        call.request.set_protocol_version(protocol::v8::kExecutionProtocolVersion);
        call.controller.set_timeout_ms(std::min(timeoutMs, kControlTimeoutMs));
        if (!Track(call.permit, call.controller.call_id(), CallKind::kControl)) {
            return false;
        }
        channel.CallMethod(binding.cancelChild, &call.controller, &call.request, &call.response, nullptr);
        return !call.controller.Failed() &&
               call.response.protocol_version() == protocol::v8::kExecutionProtocolVersion && call.response.accepted();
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
    int timeoutMs;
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
    execution_contract::ChildInvocation invocation, std::chrono::steady_clock::time_point deadline, ExecutionDone done,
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
        if (invocation.callerTaskId.empty()) {
            Deliver(
                std::move(done), ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "子调用缺少唯一父作用域")
            );
            return {};
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            Deliver(std::move(done), ExecutionOutcome::Failed(ExecutionCode::kTimeout, "子调用发起前期限已到"));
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
        protocol::v8::WriteChildInvocation(std::move(invocation), expected, &call->request);
        call->controller.set_timeout_ms(static_cast<int>(timeout));
        call->controller.set_max_retry(0);
        call->callId = call->controller.call_id();
        completion = std::make_unique<Completion>(call);
        if (!m_state->Track(call->permit, call->callId)) {
            Deliver(std::move(done), ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "子调用客户端已关闭"));
            return {};
        }
        call->done = std::move(done);
    } catch (const std::exception& error) {
        Deliver(
            std::move(done),
            ExecutionOutcome::Failed(ExecutionCode::kInternal, "子调用发起准备失败：" + std::string(error.what()))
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
        std::variant<Starting, std::weak_ptr<TaskStream::Session>> transport = Starting::kPending;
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
        deadline = std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(m_state->timeoutMs));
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
        metadata.call.remainingTimeoutMs = static_cast<std::uint64_t>(remaining);
        metadata.requesterInstanceId = m_state->callerInstanceId;
        metadata.callerPluginInstanceId = m_state->callerInstanceId;
        TaskStreamContext context;
        context.requestId = metadata.call.requestId;
        context.selection = metadata.call.selection;
        context.inputBytes = metadata.call.inputBytes;
        context.maxInputBytes = std::max<std::size_t>(1, metadata.call.inputBytes);
        context.maxResultBytes = metadata.call.maxResultBytes;
        context.deadline = deadline;
        context.receiveResult = std::move(receiveResult);
        task_stream::v8::TaskStreamOpenRequest request;
        protocol::v8::WriteChildMetadata(metadata, expectedInstanceId, request.mutable_child());
        request.set_protocol_version(8);
        auto call = std::make_shared<Call>();
        call->permit.state = m_state;
        if (!m_state->TrackCancellation(call->permit, [weak = std::weak_ptr<Call>(call)] {
                if (auto active = weak.lock()) {
                    active->Cancel();
                }
            })) {
            Deliver(
                std::move(done),
                TaskOutcome::Failed(
                    ExecutionCode::kUnavailable, "子任务流客户端已关闭", execution_contract::ExecutionFact::kNotStarted
                )
            );
            return {};
        }
        auto channel = std::shared_ptr<brpc::Channel>(m_state, &m_state->channel);
        auto session = streams.Invoke(
            std::move(channel), *m_state->binding.invokeChildStream, std::move(request), std::move(context),
            std::move(input), [call, done = std::move(done)](TaskOutcome result) { done(std::move(result)); }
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
        if (done) {
            Deliver(
                std::move(done), TaskOutcome::Failed(
                                     ExecutionCode::kInternal, "子任务流发起异常：" + std::string(error.what()),
                                     execution_contract::ExecutionFact::kNotStarted
                                 )
            );
        }
        return {};
    }
}

std::optional<TaskReport> TaskInvocationClient::OpenChildStream(
    execution_contract::ChildCallMetadata metadata, const std::string& expectedInstanceId, TaskRelay::Session& relay,
    TaskStreamContext& context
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
            task_stream::v8::TaskStreamOpenRequest request;
            task_stream::v8::TaskStreamOpenResponse response;
            brpc::Controller controller;
        } call;
        call.permit.state = m_state;
        const auto startedAt = std::chrono::steady_clock::now();
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(context.deadline - startedAt).count();
        if (remaining <= 0) {
            return rejected(ExecutionCode::kTimeout, "子调用中转发起前已超期");
        }
        metadata.call.remainingTimeoutMs =
            static_cast<std::uint64_t>(std::min(remaining, static_cast<std::int64_t>(m_state->timeoutMs)));
        metadata.requesterInstanceId = m_state->callerInstanceId;
        protocol::v8::WriteChildMetadata(metadata, expectedInstanceId, call.request.mutable_child());
        call.request.set_protocol_version(8);
        call.controller.set_timeout_ms(static_cast<int>(metadata.call.remainingTimeoutMs));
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
        if (call.response.protocol_version() != 8 || call.response.accepted() == call.response.has_error()) {
            return rejected(
                ExecutionCode::kTransportFailure, "子调用握手响应结果组合或版本无效",
                execution_contract::ExecutionFact::kMayContinue
            );
        }
        if (call.response.has_error()) {
            task_stream::v8::DeliveryOutcome encoded;
            encoded.set_protocol_version(8);
            encoded.set_request_id(metadata.call.requestId);
            *encoded.mutable_error() = call.response.error();
            auto failure = protocol::v8::ReadTaskReport(
                std::move(encoded), metadata.call.requestId, metadata.call.selection, {}, metadata.call.maxResultBytes
            );
            return TaskReport{
                std::get<execution_contract::ExecutionFailure>(std::move(failure.value)), std::move(failure.message)
            };
        }
        auto schema = protocol::v8::ReadPayloadSchema(call.response.output_schema());
        if (!schema || !IsValidUuid(call.response.plugin_instance_id()) || call.response.remaining_timeout_ms() == 0 ||
            call.response.remaining_timeout_ms() > metadata.call.remainingTimeoutMs ||
            !relay.SelectOutput(*schema, call.response.plugin_instance_id())) {
            return rejected(
                ExecutionCode::kTransportFailure, "子调用握手缺少有效输出选择或扩大了期限",
                execution_contract::ExecutionFact::kMayContinue
            );
        }
        context.outputSchema = std::move(*schema);
        context.pluginInstanceId = call.response.plugin_instance_id();
        return std::nullopt;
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

std::optional<ExecutionOutcome> TaskInvocationClient::AuthorizeExecution(
    execution_contract::ExecutionAuthorization& invocation, const std::string& expectedInstanceId
)
{
    const auto startedAt = std::chrono::steady_clock::now();
    if (invocation.binding.taskId.empty()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行确认缺少唯一 taskId");
    }
    const auto call = std::make_shared<State::Authorization>();
    call->permit.state = m_state;
    invocation.requesterInstanceId = m_state->callerInstanceId;
    protocol::v8::WriteAuthorization(invocation, expectedInstanceId, &call->request);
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
    if (call->response.protocol_version() != protocol::v8::kExecutionProtocolVersion ||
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
    execution::v8::ExecuteResponse failed;
    failed.set_protocol_version(protocol::v8::kExecutionProtocolVersion);
    failed.set_request_id(invocation.requestId);
    *failed.mutable_error() = call->response.error();
    return protocol::v8::ReadOutcome(
        std::move(failed), invocation.requestId, invocation.selection, {}, invocation.maxResultBytes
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

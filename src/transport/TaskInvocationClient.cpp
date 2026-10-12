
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
#include "task_v9.pb.h"

namespace dcp {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
constexpr int kControlTimeoutMs = 200;

void ValidateTaskRpcBinding(const TaskRpcBinding& binding)
{
    const auto check = [](const google::protobuf::MethodDescriptor* method, const char* name,
                          const google::protobuf::Descriptor* input, const google::protobuf::Descriptor* output) {
        return method && method->name() == name && method->input_type() == input && method->output_type() == output;
    };
    if (!check(
            binding.authorizeExecution, "AuthorizeExecution", task::v9::AuthorizeExecutionRequest::descriptor(),
            task::v9::AuthorizeExecutionResponse::descriptor()
        ) ||
        !check(
            binding.reportExecutionState, "ReportExecutionState", execution::v9::ExecutionStateReport::descriptor(),
            execution::v9::ExecutionControlResponse::descriptor()
        ) ||
        !check(
            binding.cancelChild, "CancelChild", task::v9::CancelChildRequest::descriptor(),
            execution::v9::ExecutionControlResponse::descriptor()
        )) {
        throw std::invalid_argument("任务 RPC 绑定缺少方法、实例规则或消息合同不匹配");
    }
    if (!check(
            binding.invokeChildStream, "InvokeChildStream", task_stream::v9::TaskStreamOpenRequest::descriptor(),
            task_stream::v9::TaskStreamOpenResponse::descriptor()
        )) {
        throw std::invalid_argument("子调用流 RPC 绑定消息合同不匹配");
    }
    const auto* service = binding.invokeChildStream->service();
    if (binding.queryTaskDelivery &&
        (!check(
             binding.queryTaskDelivery, "QueryTaskDelivery", task::v9::QueryTaskDeliveryRequest::descriptor(),
             task::v9::QueryTaskDeliveryResponse::descriptor()
         ) ||
         binding.queryTaskDelivery->service() != service)) {
        throw std::invalid_argument("授权确认查询的方法、消息合同或所属服务不匹配");
    }
    if (binding.authorizeExecution->service() != service || binding.reportExecutionState->service() != service ||
        binding.cancelChild->service() != service || binding.invokeChildStream->service() != service) {
        throw std::invalid_argument("任务 RPC 方法必须来自同一个服务");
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
        task::v9::AuthorizeExecutionRequest request;
        task::v9::AuthorizeExecutionResponse response;
        brpc::Controller controller;
    };
    struct AuthorizationQuery
    {
        Permit permit;
        task::v9::QueryTaskDeliveryRequest request;
        task::v9::QueryTaskDeliveryResponse response;
        brpc::Controller controller;
    };

    template <typename Request>
    struct ControlCall
    {
        // 同步控制 RPC 也拥有完整请求与尾部；Permit 最后归还。
        Permit permit;
        Request request;
        execution::v9::ExecutionControlResponse response;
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
        ControlCall<execution::v9::ExecutionStateReport> call;
        call.permit.state = shared_from_this();
        protocol::v9::WriteExecutionState(state, call.request.mutable_state());
        call.request.set_reporter_instance_id(callerInstanceId);
        call.request.set_protocol_version(protocol::v9::kExecutionProtocolVersion);
        call.request.set_expected_instance_id(expectedInstanceId);
        // 沿用退出控制的短期限，不能继承业务执行的长超时。
        call.controller.set_timeout_ms(std::min(timeoutMs, kControlTimeoutMs));
        if (!Track(call.permit, call.controller.call_id(), CallKind::kControl)) {
            return false;
        }
        channel.CallMethod(binding.reportExecutionState, &call.controller, &call.request, &call.response, nullptr);
        return !call.controller.Failed() &&
               call.response.protocol_version() == protocol::v9::kExecutionProtocolVersion && call.response.accepted();
    }

    bool CancelChild(
        const std::string& caller, const std::string& requestId, const std::string& expectedInstanceId,
        const std::string& callerPluginInstanceId
    )
    {
        ControlCall<task::v9::CancelChildRequest> call;
        call.permit.state = shared_from_this();
        call.request.set_caller_task_id(caller);
        call.request.set_requester_instance_id(callerInstanceId);
        call.request.set_caller_plugin_instance_id(callerPluginInstanceId);
        call.request.set_child_request_id(requestId);
        call.request.set_expected_instance_id(expectedInstanceId);
        call.request.set_protocol_version(protocol::v9::kExecutionProtocolVersion);
        call.controller.set_timeout_ms(std::min(timeoutMs, kControlTimeoutMs));
        if (!Track(call.permit, call.controller.call_id(), CallKind::kControl)) {
            return false;
        }
        channel.CallMethod(binding.cancelChild, &call.controller, &call.request, &call.response, nullptr);
        return !call.controller.Failed() &&
               call.response.protocol_version() == protocol::v9::kExecutionProtocolVersion && call.response.accepted();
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
        context.inputEncoding = metadata.call.inputEncoding;
        context.inputBytes = metadata.call.inputBytes;
        context.maxInputBytes = std::max<std::size_t>(1, metadata.call.inputBytes);
        context.maxResultBytes = metadata.call.maxResultBytes;
        context.deadline = deadline;
        context.receiveResult = std::move(receiveResult);
        task_stream::v9::TaskStreamOpenRequest request;
        protocol::v9::WriteChildMetadata(metadata, expectedInstanceId, request.mutable_child());
        request.set_protocol_version(9);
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
            task_stream::v9::TaskStreamOpenRequest request;
            task_stream::v9::TaskStreamOpenResponse response;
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
        protocol::v9::WriteChildMetadata(metadata, expectedInstanceId, call.request.mutable_child());
        call.request.set_protocol_version(9);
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
        if (call.response.protocol_version() != 9 || call.response.accepted() == call.response.has_error()) {
            return rejected(
                ExecutionCode::kTransportFailure, "子调用握手响应结果组合或版本无效",
                execution_contract::ExecutionFact::kMayContinue
            );
        }
        if (call.response.has_error()) {
            task_stream::v9::DeliveryOutcome encoded;
            encoded.set_protocol_version(protocol::v9::kExecutionProtocolVersion);
            encoded.set_request_id(metadata.call.requestId);
            *encoded.mutable_error() = call.response.error();
            auto failure = protocol::v9::ReadTaskReport(
                std::move(encoded), metadata.call.requestId, metadata.call.selection, {}, metadata.call.maxResultBytes
            );
            return TaskReport{
                std::get<execution_contract::ExecutionFailure>(std::move(failure.value)), std::move(failure.message)
            };
        }
        auto schema = protocol::v9::ReadPayloadEncoding(call.response.output_encoding());
        auto inputEncoding = protocol::v9::ReadPayloadEncoding(call.response.input_encoding());
        if (!schema || !inputEncoding || !IsValidUuid(call.response.plugin_instance_id()) ||
            call.response.remaining_timeout_ms() == 0 ||
            call.response.remaining_timeout_ms() > metadata.call.remainingTimeoutMs ||
            !relay.SelectOperation(
                *inputEncoding, *schema, call.response.plugin_instance_id(),
                {call.response.selected_target().plugin_id(), call.response.selected_target().exact_version(),
                 call.response.selected_target().package_digest()}
            )) {
            return rejected(
                ExecutionCode::kTransportFailure, "子调用握手缺少有效输出选择或扩大了期限",
                execution_contract::ExecutionFact::kMayContinue
            );
        }
        context.selection.release = {
            call.response.selected_target().plugin_id(), call.response.selected_target().exact_version(),
            call.response.selected_target().package_digest()
        };
        context.inputEncoding = *inputEncoding;
        context.outputEncoding = *schema;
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
    protocol::v9::WriteAuthorization(invocation, expectedInstanceId, &call->request);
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
        if (m_state->binding.queryTaskDelivery) {
            const auto elapsed =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt)
                    .count();
            if (elapsed >= static_cast<std::int64_t>(invocation.remainingTimeoutMs)) {
                return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "执行授权响应丢失时原调用期限已到");
            }
            State::AuthorizationQuery query;
            query.permit.state = m_state;
            query.request.set_protocol_version(protocol::v9::kExecutionProtocolVersion);
            query.request.set_task_id(invocation.binding.taskId);
            query.request.set_plugin_instance_id(m_state->callerInstanceId);
            query.request.set_expected_node_instance_id(expectedInstanceId);
            const auto remaining = invocation.remainingTimeoutMs - static_cast<std::uint64_t>(elapsed);
            query.controller.set_timeout_ms(static_cast<int>(
                std::min(remaining, static_cast<std::uint64_t>(std::min(m_state->timeoutMs, kControlTimeoutMs)))
            ));
            if (!m_state->Track(query.permit, query.controller.call_id())) {
                return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "授权确认查询已停止");
            }
            m_state->channel.CallMethod(
                m_state->binding.queryTaskDelivery, &query.controller, &query.request, &query.response, nullptr
            );
            if (!query.controller.Failed() &&
                query.response.protocol_version() == protocol::v9::kExecutionProtocolVersion &&
                query.response.found() && query.response.execution_authorized() &&
                query.response.state() == task::v9::AUTHORIZED) {
                const auto totalElapsed =
                    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt)
                        .count();
                if (totalElapsed >= static_cast<std::int64_t>(invocation.remainingTimeoutMs)) {
                    return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "查询原执行授权期间调用期限已到");
                }
                invocation.remainingTimeoutMs -= static_cast<std::uint64_t>(totalElapsed);
                return std::nullopt;
            }
        }
        return ExecutionOutcome::Failed(
            ExecutionCode::kTransportFailure, "执行确认 RPC 失败：" + call->controller.ErrorText()
        );
    }
    if (call->response.protocol_version() != protocol::v9::kExecutionProtocolVersion ||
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
    task_stream::v9::DeliveryOutcome failed;
    failed.set_protocol_version(protocol::v9::kExecutionProtocolVersion);
    failed.set_request_id(invocation.requestId);
    *failed.mutable_error() = call->response.error();
    auto rejected =
        protocol::v9::ReadTaskReport(failed, invocation.requestId, invocation.selection, {}, invocation.maxResultBytes);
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

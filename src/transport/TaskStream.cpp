#include "TaskStream.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/stream.h>
#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <butil/iobuf.h>

#include "ExecutionCodec.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "task_stream_v8.pb.h"

namespace dcp {
namespace {
using Clock = std::chrono::steady_clock;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionFact;
using execution_contract::ExecutionFailure;
using execution_contract::ExecutionOutcome;
using Frame = task_stream::v8::TaskStreamFrame;
constexpr unsigned char kDataTag = 0;
constexpr unsigned char kControlTag = 1;
constexpr std::size_t kMaxControlBytes = 128 * 1024;
constexpr std::uint32_t kStreamVersion = 8;
constexpr std::int64_t kDeadlinePollMs = 20;
// 只延续超时失败通知的通信尾部，不延长执行或成功交付期限；外部 Close 可立即结束。
constexpr auto kFailureDrainGrace = std::chrono::milliseconds(50);

bool ValidDigest(std::string_view value)
{
    return value.size() == 64 && std::all_of(value.begin(), value.end(), [](char digit) {
               return (digit >= '0' && digit <= '9') || (digit >= 'a' && digit <= 'f');
           });
}
void Deliver(TaskDone done, TaskOutcome outcome) noexcept
{
    if (!done) {
        return;
    }
    try {
        done(std::move(outcome));
    } catch (...) {
        ERRLOG("流式任务完成通知异常，完成权不再交付");
    }
}
void ValidateContext(const TaskStreamContext& context, bool awaitingSelection = false)
{
    if (context.requestId.empty() || context.requestId.size() > 128 ||
        ValidatePluginRelease(context.selection.release) || context.selection.operation.empty() ||
        context.selection.operation.size() > 128 || ValidatePayloadSchema(context.selection.input) ||
        ((!awaitingSelection || !context.outputSchema.id.empty() || !context.pluginInstanceId.empty()) &&
         ValidatePayloadSchema(context.outputSchema)) ||
        (!context.pluginInstanceId.empty() && !IsValidUuid(context.pluginInstanceId)) || context.maxInputBytes == 0 ||
        context.maxResultBytes == 0) {
        throw std::invalid_argument("流式调用的冻结身份、schema 或预算无效");
    }
    if (context.deadline > Clock::now() + std::chrono::milliseconds(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("流式调用期限超过通信支持范围");
    }
}
TaskReport Metadata(const TaskOutcome& outcome)
{
    if (const auto* success = std::get_if<TaskSuccess>(&outcome.value)) {
        return {
            TaskDelivered{success->result.Schema(), success->result.ByteSize(), success->receipt},
            outcome.message.substr(0, protocol::v8::kMaxMessageBytes)
        };
    }
    const auto& failure = std::get<ExecutionFailure>(outcome.value);
    // 复用业务错误合法组合检查，再保留原始有限诊断及执行事实。
    auto checked = ExecutionOutcome::Failed(
        failure.code, outcome.message.substr(0, protocol::v8::kMaxMessageBytes),
        failure.diagnostics.substr(0, protocol::v8::kMaxDiagnosticBytes), failure.externalCode,
        failure.fact == ExecutionFact::kMayContinue
    );
    if (failure.fact == ExecutionFact::kNotStarted) {
        checked.ConfirmNotStarted();
    }
    return {std::get<ExecutionFailure>(std::move(checked.value)), std::move(checked.message)};
}
timespec WallDeadline(Clock::time_point deadline)
{
    const auto remaining = std::max(deadline - Clock::now(), Clock::duration::zero());
    const auto due = std::chrono::system_clock::now() + remaining;
    const auto seconds = std::chrono::time_point_cast<std::chrono::seconds>(due);
    return {
        static_cast<time_t>(seconds.time_since_epoch().count()),
        static_cast<long>(std::chrono::duration_cast<std::chrono::nanoseconds>(due - seconds).count())
    };
}
}  // namespace

struct TaskStream::State
{
    explicit State(TaskStreamOptions options)
        : options(std::move(options))
    {
    }
    TaskStreamOptions options;
    mutable bthread::Mutex mutex;
    bthread::ConditionVariable changed;
    std::map<std::uint64_t, std::shared_ptr<Session::Impl>> sessions;
    std::uint64_t sequence = 0;
    std::map<std::uint64_t, brpc::CallId> handshakes;
    std::size_t senders = 0;
    std::size_t receivers = 0;
    std::size_t outgoingBytes = 0;
    std::size_t workers = 0;
    std::size_t callbackTails = 0;
    bool closed = false;
};

struct TaskStream::Session::Impl final : brpc::StreamInputHandler, std::enable_shared_from_this<Impl>
{
    /** @brief 覆盖同步发起及回调尾部；仅登记消失不能证明借用资源已退出。 */
    class CallbackTail
    {
    public:
        explicit CallbackTail(std::shared_ptr<State> state)
            : m_state(std::move(state))
        {
            std::lock_guard<bthread::Mutex> lock(m_state->mutex);
            ++m_state->callbackTails;
        }
        ~CallbackTail()
        {
            std::lock_guard<bthread::Mutex> lock(m_state->mutex);
            --m_state->callbackTails;
            m_state->changed.notify_all();
        }
        CallbackTail(const CallbackTail&) = delete;
        CallbackTail& operator=(const CallbackTail&) = delete;

    private:
        std::shared_ptr<State> m_state;
    };
    enum class TransportPhase
    {
        kOpen,
        kFailing,
        kClosing,
        kClosed
    };

    struct Outgoing
    {
        std::shared_ptr<State> state;
        payload::Payload payload;
        std::optional<Frame> terminal;
        std::size_t bytes = 0;
        ~Outgoing()
        {
            // 发送源和文件读取权先退出，再归还真实字节；避免随后接纳形成未计费重叠。
            payload = payload::Payload{};
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            state->outgoingBytes -= bytes;
            state->changed.notify_all();
        }
    };
    struct ReceivePermit
    {
        explicit ReceivePermit(std::shared_ptr<State> state)
            : state(std::move(state))
        {
        }
        ~ReceivePermit()
        {
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            --state->receivers;
            state->changed.notify_all();
        }
        std::shared_ptr<State> state;
    };
    struct Worker
    {
        Worker(std::shared_ptr<Impl> session, std::shared_ptr<Outgoing> outgoing)
            : session(std::move(session))
            , outgoing(std::move(outgoing))
        {
        }
        ~Worker()
        {
            auto state = session->state;
            outgoing.reset();
            session.reset();
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            --state->workers;
            state->changed.notify_all();
        }
        std::shared_ptr<Impl> session;
        std::shared_ptr<Outgoing> outgoing;
    };

    /** @brief 一份正在接收的载荷和其容量许可共同拥有同一使用期。 */
    struct Receiving
    {
        payload::PayloadReceiver receiver;
        std::shared_ptr<ReceivePermit> permit;
    };
    /** @brief 每个阶段只拥有该阶段合法的资源；完成权在锁内一次领取。 */
    class ClientCall
    {
    public:
        enum class Stage
        {
            kSendingInput,
            kWaitingResult,
            kCompleted
        };
        ClientCall(payload::Payload input, TaskDone done)
            : m_phase(std::move(input))
            , m_done(std::move(done))
        {
        }
        std::optional<payload::Payload> StartInput()
        {
            auto* handshake = std::get_if<payload::Payload>(&m_phase);
            if (!handshake) {
                return std::nullopt;
            }
            auto source = std::move(*handshake);
            m_phase = Stage::kSendingInput;
            return source;
        }
        void AcceptInput()
        {
            if (!HasStage(Stage::kSendingInput)) {
                throw std::invalid_argument("输入接纳确认与客户端阶段不匹配");
            }
            m_phase = Stage::kWaitingResult;
        }
        bool IsHandshaking() const { return std::holds_alternative<payload::Payload>(m_phase); }
        bool CanReceive() const { return HasStage(Stage::kWaitingResult); }
        void BeginResult(Receiving receiving)
        {
            if (!CanReceive()) {
                throw std::invalid_argument("结果头必须在输入已接纳后到达");
            }
            m_phase = std::move(receiving);
        }
        Receiving* Incoming() { return std::get_if<Receiving>(&m_phase); }
        TaskDone Complete()
        {
            if (HasStage(Stage::kCompleted)) {
                return {};
            }
            auto completion = m_done;
            m_phase = Stage::kCompleted;
            return completion;
        }
        TaskDone Release() { return std::move(m_done); }
        void RegisterHandshake(brpc::CallId id) { m_handshake = id; }
        void FinishHandshake() { m_handshake.reset(); }
        std::optional<brpc::CallId> PendingHandshake() const { return m_handshake; }

    private:
        bool HasStage(Stage expected) const
        {
            const auto* stage = std::get_if<Stage>(&m_phase);
            return stage && *stage == expected;
        }
        // Payload 表示待发送输入，Receiving 表示结果接收，其余阶段不持有正文。
        std::variant<payload::Payload, Receiving, Stage> m_phase;
        TaskDone m_done;
        // RPC 尾部独立于结果通知，取消只借用带代次 CallId，不借 Controller。
        std::optional<brpc::CallId> m_handshake;
    };
    class ServerCall
    {
    public:
        enum class Stage
        {
            kWaitingInput,
            kWaitingOutcome,
            kReturningResult,
            kReturningFailure,
            kCompleted
        };
        explicit ServerCall(Execute execute)
            : m_execute(std::move(execute))
        {
        }
        bool CanReceive() const { return HasStage(Stage::kWaitingInput); }
        void BeginInput(Receiving receiving)
        {
            if (!CanReceive()) {
                throw std::invalid_argument("输入头与服务端阶段不匹配");
            }
            m_phase = std::move(receiving);
        }
        Receiving* Incoming() { return std::get_if<Receiving>(&m_phase); }
        void AcceptInput()
        {
            if (!Incoming()) {
                throw std::invalid_argument("完整输入与服务端阶段不匹配");
            }
            m_phase = Stage::kWaitingOutcome;
        }
        bool IsWaitingOutcome() const { return HasStage(Stage::kWaitingOutcome); }
        bool ClaimResult()
        {
            if (!IsWaitingOutcome()) {
                return false;
            }
            m_phase = Stage::kReturningResult;
            return true;
        }
        void ConfirmResult()
        {
            if (!HasStage(Stage::kReturningResult) && !HasStage(Stage::kReturningFailure)) {
                throw std::invalid_argument("结果交付确认与服务端阶段不匹配");
            }
            m_phase = Stage::kCompleted;
        }
        bool InputWasAccepted() const
        {
            return !HasStage(Stage::kWaitingInput) && !std::holds_alternative<Receiving>(m_phase) &&
                   !HasStage(Stage::kReturningFailure);
        }
        void RejectInput() { m_phase = Stage::kReturningFailure; }
        bool IsRejectingInput() const { return HasStage(Stage::kReturningFailure); }
        Execute Executor() const { return m_execute; }
        Execute Close()
        {
            m_phase = Stage::kCompleted;
            return std::move(m_execute);
        }

    private:
        bool HasStage(Stage expected) const
        {
            const auto* stage = std::get_if<Stage>(&m_phase);
            return stage && *stage == expected;
        }
        // 接收阶段拥有正文及许可，其余阶段只保存明确的阶段值。
        std::variant<Stage, Receiving> m_phase{Stage::kWaitingInput};
        Execute m_execute;
    };

    Impl(std::shared_ptr<State> state, TaskStreamContext context, payload::Payload input, TaskDone done)
        : state(std::move(state))
        , context(std::move(context))
        , call(std::in_place_type<ClientCall>, std::move(input), std::move(done))
    {
    }
    Impl(std::shared_ptr<State> state, TaskStreamContext context, Execute execute)
        : state(std::move(state))
        , context(std::move(context))
        , call(std::in_place_type<ServerCall>, std::move(execute))
    {
    }
    // 登记表拥有本会话直到 on_closed；冻结合同不含可变流程状态。
    std::shared_ptr<State> state;
    TaskStreamContext context;
    std::uint64_t registrationId = 0;
    std::atomic<brpc::StreamId> streamId{brpc::INVALID_STREAM_ID};
    // 发送背压只观察关闭信号；业务阶段和资源交接由同一个 mutex 维护。
    std::atomic<TransportPhase> transport{TransportPhase::kOpen};
    // 仅 kFailing 使用；与阶段在同一 mutex 内建立，接收失败确认不运行任何业务。
    Clock::time_point failureDrainDeadline = Clock::time_point::max();
    std::mutex mutex;
    std::variant<ClientCall, ServerCall> call;

    bool IsClient() const noexcept { return std::holds_alternative<ClientCall>(call); }
    bool IsClosing() const noexcept { return transport.load() != TransportPhase::kOpen; }
    bool ReceivesMessages() const noexcept
    {
        const auto phase = transport.load();
        return phase == TransportPhase::kOpen || phase == TransportPhase::kFailing;
    }
    Receiving* CurrentReceiving()
    {
        return std::visit([](auto& endpoint) { return endpoint.Incoming(); }, call);
    }

    Frame Control() const
    {
        Frame frame;
        frame.set_protocol_version(kStreamVersion);
        frame.set_request_id(context.requestId);
        return frame;
    }
    bool Write(const butil::IOBuf& packet)
    {
        while (!IsClosing() && Clock::now() < context.deadline) {
            const auto result = brpc::StreamWrite(streamId.load(), packet);
            if (result == 0) {
                return true;
            }
            if (result != EAGAIN) {
                return false;
            }
            const auto deadline = WallDeadline(context.deadline);
            if (brpc::StreamWait(streamId.load(), &deadline) != 0) {
                return false;
            }
        }
        return false;
    }
    butil::IOBuf Packet(const Frame& frame) const
    {
        const auto bytes = frame.SerializeAsString();
        if (bytes.size() > kMaxControlBytes) {
            throw std::invalid_argument("流控制帧超过元数据上限");
        }
        butil::IOBuf packet;
        packet.append(&kControlTag, 1);
        packet.append(bytes);
        return packet;
    }
    bool WriteControl(const Frame& frame) { return Write(Packet(frame)); }

    void Complete(TaskOutcome outcome)
    {
        CallbackTail tail(state);
        TaskDone completion;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (auto* client = std::get_if<ClientCall>(&call)) {
                completion = client->Complete();
            }
        }
        Deliver(std::move(completion), std::move(outcome));
        TaskDone released;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (transport.load() == TransportPhase::kClosed) {
                if (auto* client = std::get_if<ClientCall>(&call)) {
                    released = client->Release();
                }
            }
        }
    }
    void Close()
    {
        auto phase = transport.load();
        while (phase != TransportPhase::kClosed && phase != TransportPhase::kClosing &&
               !transport.compare_exchange_weak(phase, TransportPhase::kClosing)) {
        }
        state->changed.notify_all();
        const auto stream = streamId.load();
        if (stream != brpc::INVALID_STREAM_ID) {
            brpc::StreamClose(stream);
        }
    }
    void Fail(std::string message, ExecutionCode code = ExecutionCode::kTransportFailure)
    {
        if (code == ExecutionCode::kTransportFailure && Clock::now() >= context.deadline) {
            code = ExecutionCode::kTimeout;
        }
        bool confirmTimeout = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            confirmTimeout = !IsClient() && code == ExecutionCode::kTimeout;
            const auto next = confirmTimeout ? TransportPhase::kFailing : TransportPhase::kClosing;
            failureDrainDeadline = Clock::now() + kFailureDrainGrace;
            auto expected = TransportPhase::kOpen;
            if (!transport.compare_exchange_strong(expected, next)) {
                return;
            }
        }
        state->changed.notify_all();
        if (!IsClient() && streamId.load() != brpc::INVALID_STREAM_ID) {
            try {
                ExecutionFact fact;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    auto& server = std::get<ServerCall>(call);
                    fact = server.InputWasAccepted() ? ExecutionFact::kMayContinue : ExecutionFact::kNotStarted;
                    if (confirmTimeout) {
                        server.RejectInput();
                    }
                }
                auto frame = Control();
                auto failure = TaskOutcome::Failed(code, message, fact);
                protocol::v8::WriteTaskReport(
                    context.requestId, context.selection, context.outputSchema, {}, Metadata(failure),
                    frame.mutable_outcome()
                );
                if (brpc::StreamWrite(streamId.load(), Packet(frame)) == 0 && confirmTimeout) {
                    return;
                }
            } catch (...) {
                ERRLOG("流式失败通知编码异常");
            }
        }
        Complete(TaskOutcome::Failed(code, std::move(message)));
        Close();
    }

    std::optional<ExecutionFailure> ReceiveHeader(const task_stream::v8::PayloadHeader& header)
    {
        PayloadSchema expected;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const bool ready = std::visit([](const auto& endpoint) { return endpoint.CanReceive(); }, call);
            if (!ready) {
                throw std::invalid_argument("重复或乱序的载荷头");
            }
            expected = IsClient() ? context.outputSchema : context.selection.input;
        }
        auto schema = protocol::v8::ReadPayloadSchema(header.schema());
        const auto limit = IsClient() ? context.maxResultBytes : context.maxInputBytes;
        if (!schema || *schema != expected || header.length() > limit || !ValidDigest(header.sha256()) ||
            (!IsClient() && context.inputBytes && header.length() != *context.inputBytes)) {
            throw std::invalid_argument("载荷头的 schema、真实长度或摘要无效");
        }
        // 外部准入和结果接收工厂都在会话锁外运行，允许回调立即取消会话。
        if (!IsClient() && context.admitInput) {
            if (auto rejection = context.admitInput(static_cast<std::size_t>(header.length()))) {
                return rejection;
            }
        }
        std::shared_ptr<ReceivePermit> permit;
        {
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            if (state->closed || state->receivers >= state->options.maxTransfers) {
                throw std::runtime_error("流接收容量不足或已经关闭");
            }
            permit = std::make_shared<ReceivePermit>(state);
            ++state->receivers;
        }
        auto started =
            (IsClient() && context.receiveResult)
                ? context.receiveResult(std::move(*schema), static_cast<std::size_t>(header.length()), header.sha256())
                : payload::PayloadReceiver::Begin(
                      std::move(*schema), static_cast<std::size_t>(header.length()), limit, *state->options.files,
                      header.sha256()
                  );
        if (const auto* failure = std::get_if<payload::FileFailure>(&started)) {
            const auto code = failure->code == payload::FileCode::kCapacity ? ExecutionCode::kUnavailable
                                                                            : ExecutionCode::kExecutionFailed;
            const auto fact = IsClient() ? ExecutionFact::kMayContinue : ExecutionFact::kNotStarted;
            return ExecutionFailure{code, failure->message, std::nullopt, fact};
        }
        Receiving receiving{std::get<payload::PayloadReceiver>(std::move(started)), std::move(permit)};
        std::lock_guard<std::mutex> lock(mutex);
        if (IsClosing()) {
            return std::nullopt;
        }
        if (auto* client = std::get_if<ClientCall>(&call)) {
            client->BeginResult(std::move(receiving));
        } else {
            std::get<ServerCall>(call).BeginInput(std::move(receiving));
        }
        return std::nullopt;
    }
    payload::Payload FinishReceiving()
    {
        // 调用者持有会话锁；接收者与许可在完整移交后一起释放。
        auto* receiving = CurrentReceiving();
        if (!receiving) {
            throw std::invalid_argument("载荷结束前没有有效接收会话");
        }
        auto result = receiving->receiver.Finish();
        if (const auto* failure = std::get_if<payload::FileFailure>(&result)) {
            throw std::runtime_error(failure->message);
        }
        if (auto* server = std::get_if<ServerCall>(&call)) {
            server->AcceptInput();
        }
        return std::get<payload::Payload>(std::move(result));
    }

    void RejectInput(ExecutionFailure failure)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            std::get<ServerCall>(call).RejectInput();
        }
        auto frame = Control();
        // 输入发送端可能仍有有限正文在途；等对端收到拒绝后关闭，避免覆盖明确的业务错误。
        failure.fact = ExecutionFact::kNotStarted;
        TaskOutcome rejected{std::move(failure), "流输入准入拒绝"};
        protocol::v8::WriteTaskReport(
            context.requestId, context.selection, context.outputSchema, {}, Metadata(rejected), frame.mutable_outcome()
        );
        if (!WriteControl(frame)) {
            Fail("输入拒绝通知写出失败");
        }
    }

    void Send(TaskOutcome outcome)
    {
        CallbackTail tail(state);
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto* server = std::get_if<ServerCall>(&call);
            if (!server || IsClosing() || !server->ClaimResult()) {
                return;
            }
        }
        try {
            auto frame = Control();
            protocol::v8::WriteTaskReport(
                context.requestId, context.selection, context.outputSchema, context.pluginInstanceId, Metadata(outcome),
                frame.mutable_outcome()
            );
            if (!outcome.IsSucceeded()) {
                if (!WriteControl(frame)) {
                    Fail("失败结果写出失败");
                }
                return;
            }
            auto& success = std::get<TaskSuccess>(outcome.value);
            if (success.result.ByteSize() > context.maxResultBytes) {
                Fail("结果超过单次预算", ExecutionCode::kExecutionFailed);
                return;
            }
            Queue(std::move(success.result), std::move(frame));
        } catch (const std::exception& error) {
            Fail("流结果提交异常：" + std::string(error.what()), ExecutionCode::kInternal);
        }
    }
    void Queue(payload::Payload source, std::optional<Frame> terminal = std::nullopt)
    {
        auto output = std::make_shared<Outgoing>();
        output->state = state;
        output->payload = std::move(source);
        output->terminal = std::move(terminal);
        const auto bytes = output->payload.ByteSize();
        {
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            if (state->closed || bytes > state->options.maxOutgoingBytes - state->outgoingBytes) {
                throw std::runtime_error("待发送载荷真实字节容量不足");
            }
            output->bytes = bytes;
            state->outgoingBytes += bytes;
            ++state->workers;
        }
        std::unique_ptr<Worker> work;
        try {
            work = std::make_unique<Worker>(shared_from_this(), output);
            bthread_t thread;
            if (bthread_start_background(
                    &thread, nullptr,
                    [](void* raw) -> void* {
                        const std::unique_ptr<Worker> work(static_cast<Worker*>(raw));
                        work->session->SendWorker(work->outgoing);
                        return nullptr;
                    },
                    work.get()
                ) != 0) {
                throw std::runtime_error("启动流发送任务失败");
            }
            work.release();
        } catch (...) {
            if (work) {
                work.reset();
            } else {
                std::lock_guard<bthread::Mutex> lock(state->mutex);
                --state->workers;
                state->changed.notify_all();
            }
            throw;
        }
    }
    void SendWorker(const std::shared_ptr<Outgoing>& output) noexcept
    {
        bool sender = false;
        try {
            {
                std::unique_lock<bthread::Mutex> lock(state->mutex);
                while (!state->closed && !IsClosing() && state->senders >= state->options.maxTransfers &&
                       Clock::now() < context.deadline) {
                    state->changed.wait_until(lock, WallDeadline(context.deadline));
                }
                if (state->closed || IsClosing() || Clock::now() >= context.deadline) {
                    throw std::runtime_error("等待流发送容量时已停止或超期");
                }
                ++state->senders;
                sender = true;
            }
            auto header = Control();
            auto* body = IsClient() ? header.mutable_input() : header.mutable_result();
            protocol::v8::WritePayloadSchema(output->payload.Schema(), body->mutable_schema());
            body->set_length(output->payload.ByteSize());
            body->set_sha256(output->payload.Digest());
            if (!WriteControl(header)) {
                throw std::runtime_error("发送载荷头失败");
            }
            std::vector<char> buffer(std::min(payload::kChunkBytes, output->payload.ByteSize()));
            std::size_t offset = 0;
            while (offset < output->payload.ByteSize()) {
                const auto length = std::min(buffer.size(), output->payload.ByteSize() - offset);
                std::size_t received = 0;
                std::string error;
                if (!output->payload.Read(offset, buffer.data(), length, received, error) || received != length) {
                    throw std::runtime_error("读取发送载荷失败：" + error);
                }
                butil::IOBuf packet;
                packet.append(&kDataTag, 1);
                packet.append(buffer.data(), received);
                if (!Write(packet)) {
                    throw std::runtime_error("发送载荷块失败");
                }
                offset += received;
            }
            const auto& terminal = output->terminal;
            if (terminal) {
                if (!WriteControl(*terminal)) {
                    throw std::runtime_error("发送完整结果通知失败");
                }
            } else {
                auto finished = Control();
                finished.set_input_finished(true);
                if (!WriteControl(finished)) {
                    throw std::runtime_error("发送完整输入通知失败");
                }
            }
        } catch (const std::exception& error) {
            Fail(error.what());
        } catch (...) {
            Fail("流发送边界发生未知异常");
        }
        std::lock_guard<bthread::Mutex> lock(state->mutex);
        if (sender) {
            --state->senders;
        }
        state->changed.notify_all();
    }

    void Process(const butil::IOBuf& packet)
    {
        if (transport.load() == TransportPhase::kFailing) {
            bool expired;
            {
                std::lock_guard<std::mutex> lock(mutex);
                expired = Clock::now() >= failureDrainDeadline;
            }
            if (expired) {
                Close();
                return;
            }
            if (packet.empty() || packet.size() > kMaxControlBytes + 1) {
                return;
            }
            unsigned char tag;
            packet.copy_to(&tag, 1);
            if (tag != kControlTag) {
                return;
            }
            auto bytes = packet.to_string();
            Frame confirmation;
            if (confirmation.ParseFromArray(bytes.data() + 1, static_cast<int>(bytes.size() - 1)) &&
                confirmation.protocol_version() == kStreamVersion && confirmation.request_id() == context.requestId &&
                confirmation.has_result_received() && confirmation.result_received()) {
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    std::get<ServerCall>(call).ConfirmResult();
                }
                Close();
            }
            return;
        }
        if (IsClosing()) {
            return;
        }
        if (Clock::now() >= context.deadline) {
            Fail("流数据到达时调用期限已过", ExecutionCode::kTimeout);
            return;
        }
        unsigned char tag = 255;
        if (packet.empty() || packet.copy_to(&tag, 1) != 1) {
            throw std::invalid_argument("流帧为空");
        }
        if (!IsClient()) {
            std::lock_guard<std::mutex> lock(mutex);
            if (std::get<ServerCall>(call).IsRejectingInput() && tag == kDataTag) {
                return;
            }
        }
        if (tag == kDataTag) {
            if (packet.size() - 1 > payload::kChunkBytes) {
                throw std::invalid_argument("流正文块超过上限");
            }
            std::string bytes(packet.size() - 1, '\0');
            packet.copy_to(bytes.data(), bytes.size(), 1);
            std::lock_guard<std::mutex> lock(mutex);
            auto* receiving = CurrentReceiving();
            if (!receiving || IsClosing()) {
                throw std::invalid_argument("流正文没有有效载荷头或已经结束");
            }
            if (auto failure = receiving->receiver.Write(bytes)) {
                throw std::runtime_error(failure->message);
            }
            return;
        }
        if (tag != kControlTag || packet.size() - 1 > kMaxControlBytes) {
            throw std::invalid_argument("流控制帧类型或长度非法");
        }
        std::string bytes(packet.size() - 1, '\0');
        packet.copy_to(bytes.data(), bytes.size(), 1);
        Frame frame;
        if (!frame.ParseFromString(bytes) || frame.protocol_version() != kStreamVersion ||
            frame.request_id() != context.requestId) {
            throw std::invalid_argument("流控制帧的版本或调用关联不匹配");
        }
        if ((!IsClient() && frame.has_input()) || (IsClient() && frame.has_result())) {
            if (auto rejected = ReceiveHeader(!IsClient() ? frame.input() : frame.result())) {
                if (IsClient()) {
                    auto message = rejected->diagnostics;
                    Complete({std::move(*rejected), std::move(message)});
                    Close();
                } else {
                    RejectInput(std::move(*rejected));
                }
            }
            return;
        }
        if (!IsClient() && frame.has_input_finished() && frame.input_finished()) {
            std::optional<TaskRequest> request;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (std::get<ServerCall>(call).IsRejectingInput()) {
                    return;
                }
                request.emplace(TaskRequest{context.requestId, context.selection.operation, FinishReceiving()});
            }
            auto accepted = Control();
            accepted.set_input_accepted(true);
            if (!WriteControl(accepted)) {
                throw std::runtime_error("输入接纳确认写出失败");
            }
            Execute start;
            {
                std::lock_guard<std::mutex> lock(mutex);
                start = std::get<ServerCall>(call).Executor();
            }
            if (start && !IsClosing()) {
                try {
                    start(std::move(*request), [self = shared_from_this()](TaskOutcome outcome) {
                        self->Send(std::move(outcome));
                    });
                } catch (...) {
                    bool submitted;
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        submitted = !std::get<ServerCall>(call).IsWaitingOutcome();
                    }
                    if (!submitted) {
                        Send(TaskOutcome::Failed(ExecutionCode::kInternal, "流任务执行入口异常"));
                    }
                }
            }
            return;
        }
        if (IsClient() && frame.has_input_accepted() && frame.input_accepted()) {
            std::lock_guard<std::mutex> lock(mutex);
            std::get<ClientCall>(call).AcceptInput();
            return;
        }
        if (!IsClient() && frame.has_result_received() && frame.result_received()) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                std::get<ServerCall>(call).ConfirmResult();
            }
            Close();
            return;
        }
        if (IsClient() && frame.has_outcome()) {
            PayloadSchema selectedOutput;
            std::string selectedInstance;
            {
                std::lock_guard<std::mutex> lock(mutex);
                selectedOutput = context.outputSchema;
                selectedInstance = context.pluginInstanceId;
            }
            const auto& encoded = frame.outcome();
            auto metadata = protocol::v8::ReadTaskReport(
                encoded, context.requestId, context.selection, selectedOutput, context.maxResultBytes
            );
            if (!metadata.IsSucceeded()) {
                auto received = Control();
                received.set_result_received(true);
                WriteControl(received);
                Complete({std::get<ExecutionFailure>(std::move(metadata.value)), std::move(metadata.message)});
                Close();
                return;
            }
            auto receipt = std::get<TaskDelivered>(metadata.value).receipt;
            if (!selectedInstance.empty() && receipt.pluginInstanceId != selectedInstance) {
                throw std::invalid_argument("流结果回执与冻结插件实例不匹配");
            }
            std::optional<payload::Payload> result;
            {
                std::lock_guard<std::mutex> lock(mutex);
                result.emplace(FinishReceiving());
                if (result->ByteSize() != std::get<TaskDelivered>(metadata.value).bytes) {
                    throw std::invalid_argument("交付报告长度与完整接收正文不符");
                }
            }
            auto acknowledged = Control();
            acknowledged.set_result_received(true);
            // 本地提交已经成立；确认丢失不回滚拥有数据，也不重执行。
            WriteControl(acknowledged);
            Complete(TaskOutcome::Succeeded(std::move(*result), std::move(metadata.message), std::move(receipt)));
            Close();
            return;
        }
        throw std::invalid_argument("流控制事件与方向或阶段不匹配");
    }
    int on_received_messages(brpc::StreamId, butil::IOBuf* const messages[], std::size_t count) override
    {
        CallbackTail tail(state);
        for (std::size_t index = 0; index < count && ReceivesMessages(); ++index) {
            try {
                Process(*messages[index]);
            } catch (const std::exception& error) {
                Fail("流接收失败：" + std::string(error.what()));
            } catch (...) {
                Fail("流接收发生未知异常");
            }
        }
        return 0;
    }
    void on_idle_timeout(brpc::StreamId) override
    {
        CallbackTail tail(state);
        if (transport.load() == TransportPhase::kFailing) {
            bool expired;
            {
                std::lock_guard<std::mutex> lock(mutex);
                expired = Clock::now() >= failureDrainDeadline;
            }
            if (expired) {
                Close();
            }
            return;
        }
        if (Clock::now() >= context.deadline) {
            Fail("流等待超过本跳期限", ExecutionCode::kTimeout);
        }
    }
    void on_closed(brpc::StreamId closedStream) override
    {
        CallbackTail tail(state);
        if (transport.exchange(TransportPhase::kClosed) == TransportPhase::kClosed) {
            return;
        }
        auto keep = shared_from_this();
        TaskDone completion;
        TaskDone releasedCompletion;
        Execute releasedExecute;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (auto* client = std::get_if<ClientCall>(&call)) {
                // 握手 RPC 与关闭回调可并发；具体拒绝由握手完成者交付，不能被通用关闭错误覆盖。
                if (!client->IsHandshaking() || closedStream == brpc::INVALID_STREAM_ID) {
                    completion = client->Complete();
                    releasedCompletion = client->Release();
                }

            } else {
                auto& server = std::get<ServerCall>(call);
                releasedExecute = server.Close();
            }
        }
        const auto code = Clock::now() >= context.deadline ? ExecutionCode::kTimeout : ExecutionCode::kTransportFailure;
        Deliver(std::move(completion), TaskOutcome::Failed(code, "流关闭前未交付完整结果"));
        releasedExecute = {};
        releasedCompletion = {};
        context.admitInput = {};
        context.receiveResult = {};
        context.handshakeFailure = {};
        context.classifyFailure = {};
        {
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            state->sessions.erase(registrationId);
            state->changed.notify_all();
        }
    }
};

TaskStream::TaskStream(TaskStreamOptions options)
    : m_state(std::make_shared<State>(std::move(options)))
{
    const auto& selected = m_state->options;
    if (!selected.files || selected.maxSessions == 0 || selected.maxTransfers == 0 || selected.maxOutgoingBytes == 0) {
        throw std::invalid_argument("流式任务需要有效文件存储、会话、传输和真实字节上限");
    }
}
TaskStream::~TaskStream()
{
    Close();
}

std::shared_ptr<TaskStream::Session> TaskStream::Create(
    brpc::Controller& controller, TaskStreamContext context, payload::Payload input, TaskDone done
)
{
    return CreateClient(controller, std::move(context), std::move(input), std::move(done), OutputSelection::kBound);
}
std::shared_ptr<TaskStream::Session> TaskStream::CreateClient(
    brpc::Controller& controller, TaskStreamContext context, payload::Payload input, TaskDone done,
    OutputSelection outputSelection
)
{
    const bool awaitingSelection = outputSelection == OutputSelection::kAwaitChildSelection;
    ValidateContext(context, awaitingSelection);
    if (!done) {
        throw std::invalid_argument("流式任务完成函数不能为空");
    }
    if (input.Schema() != context.selection.input || input.ByteSize() > context.maxInputBytes ||
        (context.inputBytes && *context.inputBytes != input.ByteSize()) || Clock::now() >= context.deadline) {
        Deliver(
            std::move(done),
            TaskOutcome::Failed(
                ExecutionCode::kInvalidArgument, "流输入与冻结合同不一致或超期", ExecutionFact::kNotStarted
            )
        );
        return {};
    }
    auto impl = std::make_shared<Session::Impl>(m_state, std::move(context), std::move(input), std::move(done));
    {
        std::lock_guard<bthread::Mutex> lock(m_state->mutex);
        if (!m_state->closed && m_state->sessions.size() < m_state->options.maxSessions) {
            impl->registrationId = ++m_state->sequence;
            m_state->sessions.emplace(impl->registrationId, impl);
        }
    }
    brpc::StreamOptions options;
    options.handler = impl.get();
    options.messages_in_batch = 1;
    // 单块及头标记可能跨过 1 MiB；有限框架缓冲覆盖两块，应用只保留一个待发送块。
    options.min_buf_size = 0;
    options.max_buf_size = 2 * static_cast<int>(payload::kChunkBytes);
    options.idle_timeout_ms = std::max<std::int64_t>(
        1, std::min(
               kDeadlinePollMs,
               std::chrono::duration_cast<std::chrono::milliseconds>(impl->context.deadline - Clock::now()).count()
           )
    );
    brpc::StreamId stream = brpc::INVALID_STREAM_ID;
    if (impl->registrationId == 0 || brpc::StreamCreate(&stream, controller, &options) != 0) {
        impl->on_closed(stream);
        return {};
    }
    impl->streamId.store(stream);
    if (impl->IsClosing()) {
        brpc::StreamClose(stream);
    }
    return std::shared_ptr<Session>(new Session(std::move(impl)));
}

std::shared_ptr<TaskStream::Session> TaskStream::Invoke(
    std::shared_ptr<brpc::Channel> channel, const google::protobuf::MethodDescriptor& method,
    task_stream::v8::TaskStreamOpenRequest request, TaskStreamContext context, payload::Payload input, TaskDone done
)
{
    struct HandshakePermit
    {
        HandshakePermit(std::shared_ptr<State> state, brpc::CallId id)
            : state(std::move(state))
        {
            std::lock_guard<bthread::Mutex> lock(this->state->mutex);
            if (this->state->closed) {
                throw std::invalid_argument("任务流已经关闭握手准入");
            }
            key = ++this->state->sequence;
            this->state->handshakes.emplace(key, id);
        }
        ~HandshakePermit()
        {
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            state->handshakes.erase(key);
            state->changed.notify_all();
        }
        std::shared_ptr<State> state;
        std::uint64_t key;
    };
    struct Handshake
    {
        // 完成捕获也覆盖握手真实尾部；流完成权不反向拥有本握手对象。
        std::unique_ptr<HandshakePermit> rpcTail;
        TaskDone completionTail;
        std::shared_ptr<brpc::Channel> channel;
        brpc::Controller controller;
        task_stream::v8::TaskStreamOpenRequest request;
        task_stream::v8::TaskStreamOpenResponse response;
        TaskStreamContext context;
        std::shared_ptr<Session> session;
        void Finish()
        {
            {
                std::lock_guard<std::mutex> lock(session->m_impl->mutex);
                std::get<Session::Impl::ClientCall>(session->m_impl->call).FinishHandshake();
            }
            if (controller.Failed()) {
                if (Clock::now() >= context.deadline) {
                    session->RejectHandshake(TaskOutcome::Failed(ExecutionCode::kTimeout, "任务流握手超过冻结期限"));
                } else if (context.handshakeFailure) {
                    session->RejectHandshake(context.handshakeFailure(controller.ErrorCode(), controller.ErrorText()));
                } else {
                    session->FailHandshake("任务流握手 RPC 失败：" + controller.ErrorText());
                }
                return;
            }
            if (response.protocol_version() != 8 || response.accepted() == response.has_error()) {
                session->FailHandshake("任务流握手响应版本或结果组合非法");
                return;
            }
            if (response.has_error()) {
                task_stream::v8::DeliveryOutcome encoded;
                encoded.set_protocol_version(8);
                encoded.set_request_id(context.requestId);
                *encoded.mutable_error() = response.error();
                auto failed = protocol::v8::ReadTaskReport(
                    std::move(encoded), context.requestId, context.selection, context.outputSchema,
                    context.maxResultBytes
                );
                session->RejectHandshake(
                    {std::get<ExecutionFailure>(std::move(failed.value)), std::move(failed.message)}
                );
            } else {
                if (request.has_child()) {
                    auto schema = protocol::v8::ReadPayloadSchema(response.output_schema());
                    if (!schema || !IsValidUuid(response.plugin_instance_id()) ||
                        response.remaining_timeout_ms() == 0 ||
                        response.remaining_timeout_ms() > static_cast<std::uint64_t>(std::numeric_limits<int>::max()) ||
                        !session->SelectOutput(std::move(*schema), response.plugin_instance_id())) {
                        session->FailHandshake("子调用握手未确认有效输出合同及实际实例");
                        return;
                    }
                }
                session->StartInput();
            }
        }
    };
    struct Completion final : google::protobuf::Closure
    {
        explicit Completion(std::shared_ptr<Handshake> handshake)
            : handshake(std::move(handshake))
        {
        }
        void Run() override
        {
            std::unique_ptr<Completion> self(this);
            try {
                handshake->Finish();
            } catch (...) {
                handshake->session->FailHandshake("任务流握手回调发生异常");
            }
        }
        std::shared_ptr<Handshake> handshake;
    };
    std::shared_ptr<Handshake> handshake;
    try {
        if (!channel || method.input_type() != task_stream::v8::TaskStreamOpenRequest::descriptor() ||
            method.output_type() != task_stream::v8::TaskStreamOpenResponse::descriptor()) {
            throw std::invalid_argument("任务流握手 Channel 或消息合同无效");
        }
        ValidateContext(context, request.has_child());
        handshake = std::make_shared<Handshake>();
        handshake->rpcTail = std::make_unique<HandshakePermit>(m_state, handshake->controller.call_id());
        handshake->completionTail = done;
        handshake->channel = std::move(channel);
        handshake->request = std::move(request);
        handshake->context = context;
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(context.deadline - Clock::now()).count();
        handshake->controller.set_timeout_ms(static_cast<int>(std::max<std::int64_t>(1, remaining)));
        handshake->controller.set_max_retry(0);
        handshake->controller.set_backup_request_ms(-1);
        const auto outputSelection =
            handshake->request.has_child() ? OutputSelection::kAwaitChildSelection : OutputSelection::kBound;
        handshake->session =
            CreateClient(handshake->controller, std::move(context), std::move(input), std::move(done), outputSelection);
        if (!handshake->session) {
            return {};
        }
        {
            std::lock_guard<std::mutex> lock(handshake->session->m_impl->mutex);
            std::get<Session::Impl::ClientCall>(handshake->session->m_impl->call)
                .RegisterHandshake(handshake->controller.call_id());
        }
        auto completion = std::make_unique<Completion>(handshake);
        // 发起者与完成闭包均持有握手，覆盖可能立即执行的 RPC 回调。
        auto session = handshake->session;
        handshake->channel->CallMethod(
            &method, &handshake->controller, &handshake->request, &handshake->response, completion.release()
        );
        return session;
    } catch (const std::exception& error) {
        const auto message = "无法发起任务流：" + std::string(error.what());
        if (handshake && handshake->session) {
            handshake->session->FailHandshake(message);
        } else {
            Deliver(
                std::move(done), TaskOutcome::Failed(ExecutionCode::kInternal, message, ExecutionFact::kNotStarted)
            );
        }
    }
    return {};
}

std::shared_ptr<TaskStream::Session> TaskStream::Accept(
    brpc::Controller& controller, TaskStreamContext context, Execute execute
)
{
    ValidateContext(context);
    if (!execute || Clock::now() >= context.deadline) {
        return {};
    }
    auto impl = std::make_shared<Session::Impl>(m_state, std::move(context), std::move(execute));
    {
        std::lock_guard<bthread::Mutex> lock(m_state->mutex);
        if (!m_state->closed && m_state->sessions.size() < m_state->options.maxSessions) {
            impl->registrationId = ++m_state->sequence;
            m_state->sessions.emplace(impl->registrationId, impl);
        }
    }
    brpc::StreamOptions options;
    options.handler = impl.get();
    options.messages_in_batch = 1;
    options.min_buf_size = 0;
    options.max_buf_size = 2 * static_cast<int>(payload::kChunkBytes);
    options.idle_timeout_ms = std::max<std::int64_t>(
        1, std::min(
               kDeadlinePollMs,
               std::chrono::duration_cast<std::chrono::milliseconds>(impl->context.deadline - Clock::now()).count()
           )
    );
    brpc::StreamId stream = brpc::INVALID_STREAM_ID;
    if (impl->registrationId == 0 || brpc::StreamAccept(&stream, controller, &options) != 0) {
        impl->on_closed(stream);
        return {};
    }
    impl->streamId.store(stream);
    if (impl->IsClosing()) {
        brpc::StreamClose(stream);
    }
    return std::shared_ptr<Session>(new Session(std::move(impl)));
}
void TaskStream::Close()
{
    std::vector<std::shared_ptr<Session::Impl>> closing;
    std::vector<brpc::CallId> handshakes;
    {
        std::lock_guard<bthread::Mutex> lock(m_state->mutex);
        m_state->closed = true;
        for (const auto& [key, id] : m_state->handshakes) {
            (void)key;
            handshakes.push_back(id);
        }
        for (const auto& [registrationId, session] : m_state->sessions) {
            (void)registrationId;
            closing.push_back(session);
        }
        m_state->changed.notify_all();
    }
    for (const auto id : handshakes) {
        brpc::StartCancel(id);
    }
    for (const auto& session : closing) {
        session->Close();
    }
}
bool TaskStream::WaitDrained(std::chrono::milliseconds timeout)
{
    const auto deadline = Clock::now() + timeout;
    std::unique_lock<bthread::Mutex> lock(m_state->mutex);
    while (!m_state->sessions.empty() || !m_state->handshakes.empty() || m_state->workers != 0 ||
           m_state->callbackTails != 0) {
        if (Clock::now() >= deadline) {
            return false;
        }
        m_state->changed.wait_until(lock, WallDeadline(deadline));
    }
    return true;
}
TaskStreamSnapshot TaskStream::Snapshot() const
{
    std::lock_guard<bthread::Mutex> lock(m_state->mutex);
    return {
        m_state->sessions.size(), m_state->senders, m_state->receivers, m_state->outgoingBytes,
        m_state->callbackTails + m_state->handshakes.size()
    };
}
TaskStream::Session::Session(std::shared_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}
TaskStream::Session::~Session()
{
    try {
        bool abandoned;
        {
            std::lock_guard<std::mutex> lock(m_impl->mutex);
            auto* client = std::get_if<Impl::ClientCall>(&m_impl->call);
            abandoned = client && client->IsHandshaking() && m_impl->transport.load() == Impl::TransportPhase::kClosed;
        }
        if (abandoned) {
            m_impl->Complete(TaskOutcome::Failed(ExecutionCode::kTransportFailure, "握手关闭后未启动输入交付"));
        }
    } catch (...) {
        ERRLOG("握手资源释放时的失败通知异常");
    }
}
bool TaskStream::Session::SelectOutput(PayloadSchema schema, std::string pluginInstanceId)
{
    if (ValidatePayloadSchema(schema) || !IsValidUuid(pluginInstanceId)) {
        return false;
    }
    // 选择及正文回调读取共用业务同步边界，只在持有待发输入的握手阶段建立选择。
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto* client = std::get_if<Impl::ClientCall>(&m_impl->call);
    if (!client || !client->IsHandshaking() || m_impl->IsClosing() ||
        (!m_impl->context.outputSchema.id.empty() && m_impl->context.outputSchema != schema) ||
        (!m_impl->context.pluginInstanceId.empty() && m_impl->context.pluginInstanceId != pluginInstanceId)) {
        return false;
    }
    m_impl->context.outputSchema = std::move(schema);
    m_impl->context.pluginInstanceId = std::move(pluginInstanceId);
    return true;
}
void TaskStream::Session::StartInput()
{
    Impl::CallbackTail tail(m_impl->state);
    std::optional<payload::Payload> source;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        auto* client = std::get_if<Impl::ClientCall>(&m_impl->call);
        if (!client) {
            return;
        }
        if (!m_impl->IsClosing() && !ValidatePayloadSchema(m_impl->context.outputSchema)) {
            source = client->StartInput();
        }
    }
    if (!source) {
        if (m_impl->transport.load() == Impl::TransportPhase::kClosed) {
            m_impl->Complete(TaskOutcome::Failed(ExecutionCode::kTransportFailure, "握手完成前流已关闭"));
        }
        return;
    }
    try {
        m_impl->Queue(std::move(*source));
    } catch (const std::exception& error) {
        m_impl->Fail("准备输入推送失败：" + std::string(error.what()));
    }
}

void TaskStream::Session::FailHandshake(std::string message)
{
    m_impl->Complete(TaskOutcome::Failed(ExecutionCode::kTransportFailure, std::move(message)));
    m_impl->Close();
}

void TaskStream::Session::RejectHandshake(TaskOutcome failure)
{
    Impl::CallbackTail tail(m_impl->state);
    if (failure.IsSucceeded()) {
        failure = TaskOutcome::Failed(ExecutionCode::kInternal, "握手拒绝不能包含成功结果", ExecutionFact::kNotStarted);
    }
    m_impl->Complete(std::move(failure));
    m_impl->Close();
}

void TaskStream::Session::Cancel()
{
    std::optional<brpc::CallId> handshake;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (const auto* client = std::get_if<Impl::ClientCall>(&m_impl->call)) {
            handshake = client->PendingHandshake();
        }
    }
    m_impl->Fail("流式调用已取消", ExecutionCode::kCancelled);
    if (handshake) {
        brpc::StartCancel(*handshake);
    }
}
struct TaskRelay::State
{
    TaskRelayOptions options;
    bthread::Mutex mutex;
    bthread::ConditionVariable changed;
    std::map<std::uint64_t, std::shared_ptr<Session::Impl>> sessions;
    std::uint64_t sequence = 0;
    std::size_t callbackTails = 0;
    std::size_t forwarding = 0;
    bool closed = false;
};

struct TaskRelay::Session::Impl : std::enable_shared_from_this<Impl>
{
    enum class Side
    {
        kUpstream,
        kDownstream
    };
    enum class Connection
    {
        kUnattached,
        kAttaching,
        kOpen,
        kClosed
    };
    enum class Phase
    {
        kHandshaking,
        kForwarding,
        kRejected,
        kClosing
    };
    enum class InputPhase
    {
        kAwaitHeader,
        kReceiving,
        kSent,
        kAccepted
    };
    enum class Delivery
    {
        kWaiting,
        kReported
    };
    struct ResultTransfer
    {
        std::size_t expected;
        std::size_t received = 0;
    };
    class Tail
    {
    public:
        explicit Tail(std::shared_ptr<State> state)
            : m_state(std::move(state))
        {
            std::lock_guard<bthread::Mutex> lock(m_state->mutex);
            ++m_state->callbackTails;
        }
        ~Tail()
        {
            std::lock_guard<bthread::Mutex> lock(m_state->mutex);
            --m_state->callbackTails;
            m_state->changed.notify_all();
        }

    private:
        std::shared_ptr<State> m_state;
    };
    struct Endpoint final : brpc::StreamInputHandler
    {
        Endpoint(Impl& owner, Side side)
            : owner(owner)
            , side(side)
        {
        }
        int on_received_messages(brpc::StreamId, butil::IOBuf* const packets[], std::size_t count) override
        {
            auto self = owner.shared_from_this();
            Tail tail(self->state);
            for (std::size_t index = 0; index < count; ++index) {
                try {
                    auto packet = self->RewriteFailure(side, *packets[index]);
                    const auto confirmed = self->Inspect(side, packet);
                    if (confirmed && side == Side::kDownstream && confirmed->IsSucceeded()) {
                        self->ObserveReturned();
                    }
                    if (!self->Forward(side, packet)) {
                        self->Fail("流中转已关闭、过期或发送失败");
                        break;
                    }
                    if (confirmed && side == Side::kUpstream) {
                        self->Report(*confirmed);
                    }
                } catch (const std::exception& error) {
                    self->Fail("流中转帧无效：" + std::string(error.what()));
                    break;
                } catch (...) {
                    self->Fail("流中转边界发生异常");
                    break;
                }
            }
            return 0;
        }
        void on_idle_timeout(brpc::StreamId) override
        {
            auto self = owner.shared_from_this();
            Tail tail(self->state);
            if (Clock::now() >= self->context.deadline) {
                self->Fail("流中转绝对期限已过", ExecutionCode::kTimeout);
            }
        }
        void on_closed(brpc::StreamId) override
        {
            auto self = owner.shared_from_this();
            Tail tail(self->state);
            self->Closed(side);
        }
        // handler 借用登记表持有的 Impl，直到两个 on_closed 的真实尾部结束。
        Impl& owner;
        Side side;
        Connection connection = Connection::kUnattached;
        brpc::StreamId stream = brpc::INVALID_STREAM_ID;
    };

    Impl(std::shared_ptr<State> state, TaskStreamContext context, TaskReportDone done)
        : state(std::move(state))
        , context(std::move(context))
        , done(std::move(done))
        , upstream(*this, Side::kUpstream)
        , downstream(*this, Side::kDownstream)
    {
    }
    Endpoint& Select(Side side) { return side == Side::kUpstream ? upstream : downstream; }
    Endpoint& Other(Side side) { return side == Side::kUpstream ? downstream : upstream; }

    bool Attach(Side side, brpc::Controller& controller)
    {
        Tail tail(state);
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            auto& endpoint = Select(side);
            if (phase != Phase::kHandshaking || endpoint.connection != Connection::kUnattached) {
                return false;
            }
            endpoint.connection = Connection::kAttaching;
        }
        brpc::StreamOptions options;
        options.handler = &Select(side);
        options.messages_in_batch = 1;
        options.min_buf_size = 0;
        options.max_buf_size = 2 * static_cast<int>(payload::kChunkBytes);
        options.idle_timeout_ms = kDeadlinePollMs;
        brpc::StreamId stream = brpc::INVALID_STREAM_ID;
        const auto result = side == Side::kUpstream ? brpc::StreamAccept(&stream, controller, &options)
                                                    : brpc::StreamCreate(&stream, controller, &options);
        bool close;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            auto& endpoint = Select(side);
            endpoint.stream = stream;
            if (endpoint.connection != Connection::kClosed) {
                endpoint.connection = result == 0 ? Connection::kOpen : Connection::kClosed;
            }
            close = phase == Phase::kClosing || phase == Phase::kRejected;
        }
        if (result != 0) {
            Close();
            Retire();
            return false;
        }
        if (close) {
            brpc::StreamClose(stream);
        }
        return !close;
    }
    bool ConfirmHandshake()
    {
        std::lock_guard<bthread::Mutex> lock(mutex);
        if (phase != Phase::kHandshaking || upstream.connection != Connection::kOpen ||
            downstream.connection != Connection::kOpen || ValidatePayloadSchema(context.outputSchema)) {
            return false;
        }
        phase = Phase::kForwarding;
        return true;
    }
    butil::IOBuf RewriteFailure(Side side, const butil::IOBuf& packet)
    {
        if (side != Side::kDownstream || packet.empty() || packet.size() > kMaxControlBytes + 1) {
            return packet;
        }
        unsigned char tag;
        packet.copy_to(&tag, 1);
        if (tag != kControlTag) {
            return packet;
        }
        Frame frame;
        auto bytes = packet.to_string();
        if (!frame.ParseFromArray(bytes.data() + 1, static_cast<int>(bytes.size() - 1)) || !frame.has_outcome() ||
            !frame.outcome().has_error()) {
            return packet;
        }
        TaskStreamContext frozen;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            frozen = context;
        }
        if (!frozen.classifyFailure) {
            return packet;
        }
        auto failed =
            protocol::v8::ReadTaskReport(frame.outcome(), frozen.requestId, frozen.selection, frozen.outputSchema, 0);
        auto report =
            frozen.classifyFailure({std::get<ExecutionFailure>(std::move(failed.value)), std::move(failed.message)});
        if (report.IsSucceeded()) {
            throw std::invalid_argument("中转错误政策不能制造成功交付");
        }
        protocol::v8::WriteTaskReport(
            frozen.requestId, frozen.selection, frozen.outputSchema, {},
            {std::get<ExecutionFailure>(std::move(report.value)), std::move(report.message)}, frame.mutable_outcome()
        );
        butil::IOBuf rewritten;
        rewritten.append(&tag, 1);
        rewritten.append(frame.SerializeAsString());
        return rewritten;
    }
    std::optional<TaskReport> Inspect(Side side, const butil::IOBuf& packet)
    {
        if (packet.empty() || packet.size() > payload::kChunkBytes + 1) {
            throw std::invalid_argument("帧超过有界块长度");
        }
        unsigned char tag = 0;
        packet.copy_to(&tag, 1);
        std::lock_guard<bthread::Mutex> lock(mutex);
        if (phase != Phase::kForwarding || Clock::now() >= context.deadline) {
            throw std::invalid_argument("中转会话已经关闭或过期");
        }
        if (!context.inputBytes) {
            throw std::invalid_argument("中转输入缺少冻结长度");
        }
        const auto inputBytes = context.inputBytes.value();
        if (tag == kDataTag) {
            const auto bytes = packet.size() - 1;
            if (side == Side::kUpstream) {
                if (inputPhase != InputPhase::kReceiving || bytes > inputBytes - inputReceived) {
                    throw std::invalid_argument("输入块超出已声明阶段或长度");
                }
                inputReceived += bytes;
            } else {
                auto* transfer = std::get_if<ResultTransfer>(&result);
                if (!transfer || bytes > transfer->expected - transfer->received) {
                    throw std::invalid_argument("结果块超出已声明阶段或长度");
                }
                transfer->received += bytes;
            }
            return std::nullopt;
        }
        if (tag != kControlTag || packet.size() > kMaxControlBytes + 1) {
            throw std::invalid_argument("控制帧标记或长度无效");
        }
        Frame frame;
        auto bytes = packet.to_string();
        if (!frame.ParseFromArray(bytes.data() + 1, static_cast<int>(bytes.size() - 1)) ||
            frame.protocol_version() != kStreamVersion || frame.request_id() != context.requestId) {
            throw std::invalid_argument("控制帧版本或关联不匹配");
        }
        if (side == Side::kUpstream) {
            if (frame.has_input()) {
                const auto schema = protocol::v8::ReadPayloadSchema(frame.input().schema());
                if (inputPhase != InputPhase::kAwaitHeader || !schema || *schema != context.selection.input ||
                    frame.input().length() != inputBytes || !ValidDigest(frame.input().sha256())) {
                    throw std::invalid_argument("输入头与冻结合同不符或重复");
                }
                inputPhase = InputPhase::kReceiving;
            } else if (frame.has_input_finished() && frame.input_finished()) {
                if (inputPhase != InputPhase::kReceiving || inputReceived != inputBytes) {
                    throw std::invalid_argument("输入尚未完整传递");
                }
                inputPhase = InputPhase::kSent;
            } else if (frame.has_result_received() && frame.result_received()) {
                const auto* ready = std::get_if<TaskReport>(&result);
                if (!ready) {
                    throw std::invalid_argument("尚无完整结果可确认");
                }
                return *ready;
            } else {
                throw std::invalid_argument("上游控制事件不合法");
            }
        } else if (frame.has_input_accepted() && frame.input_accepted()) {
            if (inputPhase != InputPhase::kSent) {
                throw std::invalid_argument("输入接纳确认与阶段不符");
            }
            inputPhase = InputPhase::kAccepted;
        } else if (frame.has_result()) {
            const auto schema = protocol::v8::ReadPayloadSchema(frame.result().schema());
            if (inputPhase != InputPhase::kAccepted || !std::holds_alternative<std::monostate>(result) || !schema ||
                *schema != context.outputSchema || frame.result().length() > context.maxResultBytes ||
                !ValidDigest(frame.result().sha256())) {
                throw std::invalid_argument("结果头与阶段、schema 或预算不符");
            }
            result = ResultTransfer{static_cast<std::size_t>(frame.result().length())};
        } else if (frame.has_outcome()) {
            // 只解码有限元数据，不拥有正文；成功须等上游完整提交后的确认。
            auto metadata = protocol::v8::ReadTaskReport(
                frame.outcome(), context.requestId, context.selection, context.outputSchema, context.maxResultBytes
            );
            if (const auto* success = std::get_if<TaskDelivered>(&metadata.value)) {
                const auto* transfer = std::get_if<ResultTransfer>(&result);
                if (!transfer || transfer->received != transfer->expected || success->bytes != transfer->expected ||
                    (!context.pluginInstanceId.empty() && success->receipt.pluginInstanceId != context.pluginInstanceId
                    )) {
                    throw std::invalid_argument("成功回执早于完整正文或插件实例不符");
                }
                result = TaskReport{
                    TaskDelivered{context.outputSchema, transfer->expected, success->receipt},
                    std::move(metadata.message)
                };
                return std::get<TaskReport>(result);
            } else {
                if (std::holds_alternative<TaskReport>(result)) {
                    throw std::invalid_argument("结果元数据重复");
                }
                result = TaskReport{std::get<ExecutionFailure>(std::move(metadata.value)), std::move(metadata.message)};
            }
        } else {
            throw std::invalid_argument("下游控制事件不合法");
        }
        return std::nullopt;
    }
    bool Forward(Side from, const butil::IOBuf& packet)
    {
        {
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            ++state->forwarding;
        }
        // 一次回调只保留当前块；StreamWrite 接管其 IOBuf 借用，EAGAIN 直接向来源传播背压。
        bool sent = false;
        while (Clock::now() < context.deadline) {
            brpc::StreamId target;
            {
                std::lock_guard<bthread::Mutex> lock(mutex);
                if (phase != Phase::kForwarding || Other(from).connection != Connection::kOpen) {
                    break;
                }
                target = Other(from).stream;
            }
            const auto code = brpc::StreamWrite(target, packet);
            if (code == 0) {
                sent = true;
                break;
            }
            if (code != EAGAIN) {
                break;
            }
            const auto deadline = WallDeadline(context.deadline);
            if (brpc::StreamWait(target, &deadline) != 0) {
                break;
            }
        }
        {
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            --state->forwarding;
            state->changed.notify_all();
        }
        return sent;
    }
    void ObserveReturned()
    {
        std::function<void()> returned;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            returned = context.returned;
        }
        if (returned) {
            returned();
        }
    }
    void Report(TaskReport report)
    {
        TaskReportDone completion;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            if (delivery == Delivery::kReported) {
                return;
            }
            delivery = Delivery::kReported;
            // 保留原捕获到两个 on_closed；一次通知不证明中转使用尾部结束。
            completion = done;
        }
        try {
            if (completion) {
                completion(std::move(report));
            }
        } catch (...) {
            ERRLOG("流中转交付事实通知异常");
        }
    }
    void RejectHandshake(TaskReport failure)
    {
        brpc::StreamId closing = brpc::INVALID_STREAM_ID;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            phase = Phase::kRejected;
            if (downstream.connection == Connection::kUnattached) {
                downstream.connection = Connection::kClosed;
            } else if (downstream.connection == Connection::kOpen) {
                closing = downstream.stream;
            }
        }
        Report(std::move(failure));
        if (closing != brpc::INVALID_STREAM_ID) {
            brpc::StreamClose(closing);
        }
        Retire();
    }
    void Fail(std::string message, ExecutionCode code = ExecutionCode::kTransportFailure)
    {
        bool reported;
        brpc::StreamId responseStream = brpc::INVALID_STREAM_ID;
        std::function<TaskReport(TaskReport)> classify;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            reported = delivery == Delivery::kReported;
            if (!reported) {
                classify = context.classifyFailure;
                if (phase == Phase::kForwarding && inputPhase != InputPhase::kAwaitHeader &&
                    upstream.connection == Connection::kOpen) {
                    responseStream = upstream.stream;
                }
            }
        }
        if (reported) {
            Close();
            return;
        }
        if (code == ExecutionCode::kTransportFailure && Clock::now() >= context.deadline) {
            code = ExecutionCode::kTimeout;
        }
        TaskReport failure{ExecutionFailure{code, {}, std::nullopt, ExecutionFact::kMayContinue}, std::move(message)};
        if (classify) {
            failure = classify(std::move(failure));
        }
        if (responseStream != brpc::INVALID_STREAM_ID) {
            try {
                Frame frame;
                frame.set_protocol_version(kStreamVersion);
                frame.set_request_id(context.requestId);
                protocol::v8::WriteTaskReport(
                    context.requestId, context.selection, context.outputSchema, {},
                    {std::get<ExecutionFailure>(failure.value), failure.message}, frame.mutable_outcome()
                );
                butil::IOBuf packet;
                packet.append(&kControlTag, 1);
                packet.append(frame.SerializeAsString());
                // 下游可能更早到期；回传明确失败，保留上游到调用方读到结果并关闭。
                if (brpc::StreamWrite(responseStream, packet) == 0) {
                    RejectHandshake(std::move(failure));
                    return;
                }
            } catch (...) {
                ERRLOG("中转失败事实回传异常，仍关闭并排空");
            }
        }
        Report(std::move(failure));
        Close();
    }
    void Close()
    {
        std::vector<brpc::StreamId> closing;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            phase = Phase::kClosing;
            for (auto* endpoint : {&upstream, &downstream}) {
                if (endpoint->connection == Connection::kUnattached) {
                    endpoint->connection = Connection::kClosed;
                } else if (endpoint->connection == Connection::kOpen) {
                    closing.push_back(endpoint->stream);
                }
            }
        }
        for (const auto stream : closing) {
            brpc::StreamClose(stream);
        }
        Retire();
    }
    void Closed(Side side)
    {
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            Select(side).connection = Connection::kClosed;
            // 下游握手 RPC 失败的具体错误由发起适配器取得；上游流须保留到拒绝回复写出。
            if ((phase == Phase::kHandshaking || phase == Phase::kRejected) && side == Side::kDownstream) {
                return;
            }
        }
        Fail(
            "流中转关闭前未确认完整交付",
            side == Side::kUpstream ? ExecutionCode::kCancelled : ExecutionCode::kTransportFailure
        );
    }
    void Retire()
    {
        TaskReportDone released;
        std::function<TaskReport(TaskReport)> releasedPolicy;
        std::function<void()> releasedReturned;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            if (upstream.connection != Connection::kClosed || downstream.connection != Connection::kClosed) {
                return;
            }
            released = std::move(done);
            releasedPolicy = std::move(context.classifyFailure);
            releasedReturned = std::move(context.returned);
        }
        released = {};
        releasedPolicy = {};
        releasedReturned = {};
        std::lock_guard<bthread::Mutex> lock(state->mutex);
        state->sessions.erase(registrationId);
        state->changed.notify_all();
    }
    std::shared_ptr<State> state;
    TaskStreamContext context;
    std::uint64_t registrationId = 0;
    bthread::Mutex mutex;
    Phase phase = Phase::kHandshaking;
    InputPhase inputPhase = InputPhase::kAwaitHeader;
    std::size_t inputReceived = 0;
    std::variant<std::monostate, ResultTransfer, TaskReport> result;
    Delivery delivery = Delivery::kWaiting;
    TaskReportDone done;
    Endpoint upstream;
    Endpoint downstream;
};

TaskRelay::TaskRelay(TaskRelayOptions options)
    : m_state(std::make_shared<State>())
{
    if (options.maxSessions == 0) {
        throw std::invalid_argument("中转会话上限必须为正数");
    }
    m_state->options = options;
}
TaskRelay::~TaskRelay()
{
    Close();
}
std::shared_ptr<TaskRelay::Session> TaskRelay::Accept(
    brpc::Controller& upstream, TaskStreamContext context, TaskReportDone report
)
{
    const bool awaitingSelection = false;
    return AcceptCall(upstream, std::move(context), std::move(report), awaitingSelection);
}
std::shared_ptr<TaskRelay::Session> TaskRelay::AcceptChild(
    brpc::Controller& upstream, TaskStreamContext context, TaskReportDone report
)
{
    const bool awaitingSelection = true;
    return AcceptCall(upstream, std::move(context), std::move(report), awaitingSelection);
}
std::shared_ptr<TaskRelay::Session> TaskRelay::AcceptCall(
    brpc::Controller& upstream, TaskStreamContext context, TaskReportDone report, bool awaitingSelection
)
{
    ValidateContext(context, awaitingSelection);
    if (!report || !context.inputBytes || *context.inputBytes > context.maxInputBytes ||
        Clock::now() >= context.deadline) {
        return {};
    }
    auto impl = std::make_shared<Session::Impl>(m_state, std::move(context), std::move(report));
    Session::Impl::Tail tail(m_state);
    {
        std::lock_guard<bthread::Mutex> lock(m_state->mutex);
        if (m_state->closed || m_state->sessions.size() >= m_state->options.maxSessions) {
            return {};
        }
        impl->registrationId = ++m_state->sequence;
        m_state->sessions.emplace(impl->registrationId, impl);
    }
    if (!impl->Attach(Session::Impl::Side::kUpstream, upstream)) {
        return {};
    }
    return std::shared_ptr<Session>(new Session(std::move(impl)));
}
bool TaskRelay::AcceptRejected(brpc::Controller& upstream, std::chrono::steady_clock::time_point deadline)
{
    TaskStreamContext context;
    context.deadline = deadline;
    auto impl = std::make_shared<Session::Impl>(m_state, std::move(context), [](TaskReport) {});
    Session::Impl::Tail tail(m_state);
    {
        std::lock_guard<bthread::Mutex> lock(m_state->mutex);
        if (m_state->closed || m_state->sessions.size() >= m_state->options.maxSessions) {
            return false;
        }
        impl->registrationId = ++m_state->sequence;
        m_state->sessions.emplace(impl->registrationId, impl);
    }
    if (!impl->Attach(Session::Impl::Side::kUpstream, upstream)) {
        return false;
    }
    impl->RejectHandshake(
        {ExecutionFailure{ExecutionCode::kNotDispatched, {}, std::nullopt, ExecutionFact::kNotStarted}, {}}
    );
    return true;
}
void TaskRelay::Close()
{
    std::vector<std::shared_ptr<Session::Impl>> closing;
    {
        std::lock_guard<bthread::Mutex> lock(m_state->mutex);
        m_state->closed = true;
        for (const auto& [id, session] : m_state->sessions) {
            (void)id;
            closing.push_back(session);
        }
    }
    for (const auto& session : closing) {
        session->Fail("流中转正在关闭");
    }
}
bool TaskRelay::WaitDrained(std::chrono::milliseconds timeout)
{
    const auto deadline = Clock::now() + timeout;
    std::unique_lock<bthread::Mutex> lock(m_state->mutex);
    while (!m_state->sessions.empty() || m_state->callbackTails != 0 || m_state->forwarding != 0) {
        if (Clock::now() >= deadline) {
            return false;
        }
        m_state->changed.wait_until(lock, WallDeadline(deadline));
    }
    return true;
}
TaskStreamSnapshot TaskRelay::Snapshot() const
{
    std::lock_guard<bthread::Mutex> lock(m_state->mutex);
    return {m_state->sessions.size(), m_state->forwarding, 0, 0, m_state->callbackTails};
}
TaskRelay::Session::Session(std::shared_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}
bool TaskRelay::Session::Bind(brpc::Controller& downstream)
{
    return m_impl->Attach(Impl::Side::kDownstream, downstream);
}
bool TaskRelay::Session::SelectOutput(PayloadSchema schema, std::string pluginInstanceId)
{
    if (ValidatePayloadSchema(schema) || !IsValidUuid(pluginInstanceId)) {
        return false;
    }
    Impl::Tail tail(m_impl->state);
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    if (m_impl->phase != Impl::Phase::kHandshaking ||
        (!m_impl->context.outputSchema.id.empty() && m_impl->context.outputSchema != schema) ||
        (!m_impl->context.pluginInstanceId.empty() && m_impl->context.pluginInstanceId != pluginInstanceId)) {
        return false;
    }
    m_impl->context.outputSchema = std::move(schema);
    m_impl->context.pluginInstanceId = std::move(pluginInstanceId);
    return true;
}
bool TaskRelay::Session::ConfirmHandshake()
{
    Impl::Tail tail(m_impl->state);
    return m_impl->ConfirmHandshake();
}
void TaskRelay::Session::RejectHandshake(TaskReport failure)
{
    Impl::Tail tail(m_impl->state);
    m_impl->RejectHandshake(std::move(failure));
}
void TaskRelay::Session::Reject(TaskReport failure)
{
    Impl::Tail tail(m_impl->state);
    m_impl->Report(std::move(failure));
    m_impl->Close();
}
void TaskRelay::Session::Cancel()
{
    Impl::Tail tail(m_impl->state);
    m_impl->Fail("流中转已取消", ExecutionCode::kCancelled);
}

}  // namespace dcp

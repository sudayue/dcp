#include "TaskStream.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include <brpc/callback.h>
#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/stream.h>
#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <butil/iobuf.h>
#include <butil/strings/string_util.h>
#include <butil/time.h>

#include "ExecutionCodec.h"
#include "TaskStreamInternal.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "task_execution.pb.h"
#include "workflow.pb.h"

namespace dcp {
using namespace task_stream_detail;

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
    std::size_t outgoingSize = 0;
    std::size_t workers = 0;
    std::size_t callbackTails = 0;
    bool closed = false;
};

struct TaskStream::Session::Impl final : brpc::StreamInputHandler, std::enable_shared_from_this<Impl>
{
    using RoleCallbacks = TaskStream::RoleCallbacks;
    /** @brief 覆盖同步发起及回调尾部；仅登记消失不能证明借用资源已退出。 */
    class CallbackTail
    {
    public:
        explicit CallbackTail(Impl& owner)
            : m_state(owner.state)
            , m_callbacks(owner.Callbacks())
        {
            std::lock_guard<bthread::Mutex> lock(m_state->mutex);
            ++m_state->callbackTails;
        }
        ~CallbackTail()
        {
            // 捕获先退出，再归还排空计数；调用者继续持有 Session 也不会保留业务捕获。
            m_callbacks.reset();
            std::lock_guard<bthread::Mutex> lock(m_state->mutex);
            --m_state->callbackTails;
            m_state->changed.notify_all();
        }
        CallbackTail(const CallbackTail&) = delete;
        CallbackTail& operator=(const CallbackTail&) = delete;
        const TaskStreamSourceCallbacks* Source() const
        {
            return m_callbacks ? std::get_if<TaskStreamSourceCallbacks>(m_callbacks.get()) : nullptr;
        }
        const TaskStreamExecutorCallbacks* Executor() const
        {
            return m_callbacks ? std::get_if<TaskStreamExecutorCallbacks>(m_callbacks.get()) : nullptr;
        }
        const std::shared_ptr<const RoleCallbacks>& Snapshot() const { return m_callbacks; }

    private:
        std::shared_ptr<State> m_state;
        std::shared_ptr<const RoleCallbacks> m_callbacks;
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
        std::size_t size = 0;  ///< 本发送源占用的队列容量，单位字节。
        ~Outgoing()
        {
            // 发送源和文件读取权先退出，再归还真实字节；避免随后接纳形成未计费重叠。
            payload = payload::Payload{};
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            state->outgoingSize -= size;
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
            , callbacks(this->session->Callbacks())
        {
        }
        ~Worker()
        {
            auto state = session->state;
            outgoing.reset();
            callbacks.reset();
            session.reset();
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            --state->workers;
            state->changed.notify_all();
        }
        std::shared_ptr<Impl> session;
        std::shared_ptr<Outgoing> outgoing;
        std::shared_ptr<const RoleCallbacks> callbacks;
    };

    /** @brief 一份正在接收的载荷和其容量许可共同拥有同一使用期。 */
    struct Receiving
    {
        // 先销毁接收器及其未提交正文，再归还流接收名额。
        std::unique_ptr<ReceivePermit> permit;
        payload::PayloadReceiver receiver;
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
        explicit ClientCall(payload::Payload input)
            : m_phase(std::move(input))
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
        bool Complete()
        {
            if (HasStage(Stage::kCompleted)) {
                return false;
            }
            m_phase = Stage::kCompleted;
            return true;
        }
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
            kWaitingConfirmation,
            kReturningFailure,
            kCompleted
        };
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
        void ResultSent()
        {
            if (HasStage(Stage::kReturningResult)) {
                m_phase = Stage::kWaitingConfirmation;
            }
        }
        bool IsWaitingConfirmation() const { return HasStage(Stage::kWaitingConfirmation); }
        void ConfirmResult()
        {
            if (!IsWaitingConfirmation() && !HasStage(Stage::kReturningFailure)) {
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
        void Close() { m_phase = Stage::kCompleted; }

    private:
        bool HasStage(Stage expected) const
        {
            const auto* stage = std::get_if<Stage>(&m_phase);
            return stage && *stage == expected;
        }
        // 接收阶段拥有正文及许可，其余阶段只保存明确的阶段值。
        std::variant<Stage, Receiving> m_phase{Stage::kWaitingInput};
    };

    Impl(
        std::shared_ptr<State> state, StreamContract::Value contract, payload::Payload input,
        std::shared_ptr<const RoleCallbacks> callbacks
    )
        : state(std::move(state))
        , contract(std::move(contract))
        , roles(std::move(callbacks))
        , callbackLifetime(roles)
        , call(std::in_place_type<ClientCall>, std::move(input))
    {
    }
    Impl(std::shared_ptr<State> state, TaskStreamContract contract, TaskStreamExecutorCallbacks callbacks)
        : state(std::move(state))
        , contract(std::move(contract))
        , roles(std::make_shared<const RoleCallbacks>(
              std::in_place_type<TaskStreamExecutorCallbacks>, std::move(callbacks)
          ))
        , callbackLifetime(roles)
        , call(std::in_place_type<ServerCall>)
    {
    }
    // 登记表持有会话；角色快照由实际回调、发送和握手尾部独立保持。
    std::shared_ptr<State> state;
    StreamContract contract;
    std::uint64_t registrationId = 0;
    std::atomic<brpc::StreamId> streamId{brpc::INVALID_STREAM_ID};
    // 发送背压只观察关闭信号；业务阶段和资源交接由同一个 mutex 维护。
    std::atomic<TransportPhase> transport{TransportPhase::kOpen};
    // 仅 kFailing 使用；与阶段在同一 mutex 内建立，接收失败确认不运行任何业务。
    Clock::time_point failureDrainDeadline = Clock::time_point::max();
    std::mutex mutex;
    std::shared_ptr<const RoleCallbacks> roles;
    // 弱引用只允许尚在途的握手/发送/回调继续借用同一快照，不延长业务捕获使用期。
    std::weak_ptr<const RoleCallbacks> callbackLifetime;
    std::variant<ClientCall, ServerCall> call;
    bool resultReceivedNotified = false;

    std::shared_ptr<const RoleCallbacks> Callbacks()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return roles ? roles : callbackLifetime.lock();
    }

    bool Attach(brpc::Controller& controller, StreamAttachment attachment)
    {
        CallbackTail tail(*this);
        {
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            if (!state->closed && state->sessions.size() < state->options.maxSessions) {
                registrationId = ++state->sequence;
                state->sessions.emplace(registrationId, shared_from_this());
            }
        }
        brpc::StreamOptions options;
        options.handler = this;
        options.messages_in_batch = 1;
        // 两块有限框架缓冲覆盖 1 MiB 数据块及头标记；应用只保留一个待发送块。
        options.min_buf_size = 0;
        options.max_buf_size = 2 * static_cast<int>(payload::kChunkBytes);
        const auto remainingMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(contract.Request().deadline - Clock::now()).count();
        const auto idleTimeoutMs = std::max<std::int64_t>(1, std::min(kDeadlinePollMs, remainingMs));
        options.idle_timeout_ms = idleTimeoutMs;
        brpc::StreamId stream = brpc::INVALID_STREAM_ID;
        int result = -1;
        if (registrationId != 0) {
            result = attachment == StreamAttachment::kAccept ? brpc::StreamAccept(&stream, controller, &options)
                                                             : brpc::StreamCreate(&stream, controller, &options);
        }
        if (result != 0) {
            on_closed(stream);
            return false;
        }
        streamId.store(stream);
        if (IsClosing()) {
            brpc::StreamClose(stream);
        }
        return true;
    }

    bool IsClient() const noexcept { return std::holds_alternative<ClientCall>(call); }
    bool IsClosing() const noexcept { return transport.load() != TransportPhase::kOpen; }
    void ObserveResult(const TaskReport& report)
    {
        CallbackTail tail(*this);
        const auto* callbacks = tail.Executor();
        try {
            if (callbacks && callbacks->resultReady) {
                callbacks->resultReady(report);
            }
        } catch (...) {
            ERRLOG("流式结果元数据观察异常，仍保持原交付流程");
        }
    }
    void ConfirmResult()
    {
        CallbackTail tail(*this);
        {
            std::lock_guard<std::mutex> lock(mutex);
            std::get<ServerCall>(call).ConfirmResult();
        }
        const auto* callbacks = tail.Executor();
        try {
            if (callbacks && callbacks->resultConfirmed) {
                callbacks->resultConfirmed();
            }
        } catch (...) {
            ERRLOG("流式结果交付确认通知异常，仍关闭并排空");
        }
        Close();
    }
    bool ReceivesMessages() const noexcept
    {
        const auto phase = transport.load();
        return phase == TransportPhase::kOpen || phase == TransportPhase::kFailing;
    }
    Receiving* CurrentReceiving()
    {
        return std::visit([](auto& endpoint) { return endpoint.Incoming(); }, call);
    }

    enum class WriteKind
    {
        kOrdinary,
        kResultTerminal,
    };
    bool Write(const butil::IOBuf& packet, WriteKind kind = WriteKind::kOrdinary)
    {
        while (!IsClosing() && Clock::now() < contract.Request().deadline) {
            int result;
            if (kind == WriteKind::kResultTerminal) {
                // 终态写入是非阻塞操作；写成功与等待确认同锁迁移，期限检查不能插入两者之间。
                std::lock_guard<std::mutex> lock(mutex);
                if (IsClosing() || Clock::now() >= contract.Request().deadline) {
                    return false;
                }
                result = brpc::StreamWrite(streamId.load(), packet);
                if (result == 0) {
                    std::get<ServerCall>(call).ResultSent();
                }
            } else {
                result = brpc::StreamWrite(streamId.load(), packet);
            }
            if (result == 0) {
                return true;
            }
            if (result != EAGAIN) {
                return false;
            }
            const auto deadline = WallDeadline(contract.Request().deadline);
            if (brpc::StreamWait(streamId.load(), &deadline) != 0) {
                return false;
            }
        }
        return false;
    }
    bool WriteControl(const Frame& frame, WriteKind kind = WriteKind::kOrdinary)
    {
        return Write(ControlPacket(frame), kind);
    }

    void DeliverCompletion(const TaskStreamSourceCallbacks* callbacks, TaskOutcome outcome)
    {
        if (!callbacks) {
            return;
        }
        if (!outcome.IsSucceeded()) {
            auto report = ClassifyFailure({std::get<ExecutionFailure>(outcome.value), outcome.message}, *callbacks);
            outcome = {std::get<ExecutionFailure>(std::move(report.value)), std::move(report.message)};
        }
        Deliver(callbacks->complete, std::move(outcome));
    }
    void Complete(TaskOutcome outcome)
    {
        CallbackTail tail(*this);
        bool claimed = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (auto* client = std::get_if<ClientCall>(&call)) {
                claimed = client->Complete();
            }
        }
        if (claimed) {
            DeliverCompletion(tail.Source(), std::move(outcome));
        }
    }
    /** @brief 完整结果的提交先于外部观察与 ACK；通信取消不能回滚已经接管的值。 */
    void FinishReceived(TaskReport report, TaskOutcome outcome)
    {
        CallbackTail tail(*this);
        ObserveReceived(std::move(report));
        try {
            Frame acknowledged;
            acknowledged.set_result_received(true);
            WriteControl(acknowledged);
        } catch (...) {
            ERRLOG("完整结果接管确认发送异常，仍交付已提交结果");
        }
        DeliverCompletion(tail.Source(), std::move(outcome));
        Close();
    }
    void CompleteHandshakeFailure(
        const std::function<TaskOutcome(int, std::string)>& failurePolicy, int code, std::string message
    )
    {
        CallbackTail tail(*this);
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!std::get<ClientCall>(call).Complete()) {
                return;
            }
        }
        auto outcome = TaskOutcome::Failed(ExecutionCode::kTransportFailure, "任务流握手 RPC 失败：" + message);
        try {
            if (failurePolicy) {
                outcome = failurePolicy(code, message);
                if (outcome.IsSucceeded()) {
                    outcome = TaskOutcome::Failed(
                        ExecutionCode::kInternal, "握手失败政策不能制造成功结果", ExecutionFact::kNotStarted
                    );
                }
            }
        } catch (...) {
            ERRLOG("握手失败政策异常，保留原失败事实并继续收口");
        }
        DeliverCompletion(tail.Source(), std::move(outcome));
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
        CallbackTail tail(*this);
        if (code == ExecutionCode::kTransportFailure && Clock::now() >= contract.Request().deadline) {
            code = ExecutionCode::kTimeout;
        }
        bool confirmTimeout = false;
        bool preserveSentResult = false;
        bool claimed = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            confirmTimeout = !IsClient() && code == ExecutionCode::kTimeout;
            preserveSentResult = !IsClient() && std::get<ServerCall>(call).IsWaitingConfirmation();
            const auto next = confirmTimeout ? TransportPhase::kFailing : TransportPhase::kClosing;
            auto expected = TransportPhase::kOpen;
            if (!transport.compare_exchange_strong(expected, next)) {
                return;
            }
            // 仅首次失败迁移建立绝对尾部期限；迟到或重复取消不能延长资源占用。
            failureDrainDeadline = Clock::now() + kFailureDrainGrace;
            if (auto* client = std::get_if<ClientCall>(&call)) {
                // 原因与完成权同锁确定；真实关闭不能把已赢得的主动取消改为远端失联。
                claimed = client->Complete();
            }
        }
        state->changed.notify_all();
        if (preserveSentResult) {
            // 完整终态已写出，任何停止都不能再发送第二份终态。期限失败保留有限 ACK 尾部；
            // 主动关闭直接结束通信，由既有原报告恢复确认，不伪造新的失败候选。
            if (!confirmTimeout) {
                Close();
            }
            return;
        }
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
                Frame frame;
                auto failure = TaskOutcome::Failed(code, message, fact);
                const auto report = Metadata(failure);
                protocol::WriteTaskReport(contract.Request().requestId, report, frame.mutable_outcome());
                ObserveResult(report);
                if (brpc::StreamWrite(streamId.load(), ControlPacket(frame)) == 0 && confirmTimeout) {
                    return;
                }
            } catch (...) {
                ERRLOG("流式失败通知编码异常");
            }
        }
        if (claimed) {
            DeliverCompletion(tail.Source(), TaskOutcome::Failed(code, std::move(message)));
        }
        Close();
    }

    std::optional<ExecutionFailure> BeginReceive(std::uint64_t length)
    {
        PayloadEncoding encoding;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const bool ready = std::visit([](const auto& endpoint) { return endpoint.CanReceive(); }, call);
            if (!ready) {
                throw std::invalid_argument("重复或乱序的载荷头");
            }
            encoding = IsClient() ? contract.OutputEncoding() : contract.InputEncoding();
        }
        const auto request = contract.Request();
        const auto receiveLimit = IsClient() ? request.maxResultSize : request.maxInputSize;
        // 输入长度已在建流 RPC 边界解析；只有线上新到达的结果头需要校验长度。
        if (IsClient() && (length > receiveLimit || length > std::numeric_limits<std::size_t>::max())) {
            throw std::invalid_argument("结果头超过实例固定上限");
        }
        const auto bodySize = static_cast<std::size_t>(length);
        // 快照覆盖可重入的准入及接收工厂，真实关闭不清空正在使用的函数对象。
        CallbackTail tail(*this);
        const auto* executor = tail.Executor();
        const auto* source = tail.Source();
        if (executor && executor->admitInput) {
            if (auto rejection = executor->admitInput(bodySize)) {
                return rejection;
            }
        }
        std::unique_ptr<ReceivePermit> permit;
        {
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            if (state->closed || state->receivers >= state->options.maxTransfers) {
                throw std::runtime_error("流接收容量不足或已经关闭");
            }
            permit = std::make_unique<ReceivePermit>(state);
            ++state->receivers;
        }
        const auto* factory = source ? &source->receiveResult : &executor->receiveInput;
        auto started = *factory ? (*factory)(encoding, bodySize)
                                : payload::PayloadReceiver::Begin(bodySize, receiveLimit, *state->options.files);
        if (const auto* failure = std::get_if<storage::FileFailure>(&started)) {
            const auto code = failure->code == storage::FileCode::kCapacity ? ExecutionCode::kUnavailable
                                                                            : ExecutionCode::kExecutionFailed;
            const auto fact = IsClient() ? ExecutionFact::kMayContinue : ExecutionFact::kNotStarted;
            return ExecutionFailure{code, failure->message, std::nullopt, fact};
        }
        Receiving receiving{std::move(permit), std::get<payload::PayloadReceiver>(std::move(started))};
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
        if (const auto* failure = std::get_if<storage::FileFailure>(&result)) {
            throw std::runtime_error(failure->message);
        }
        if (auto* server = std::get_if<ServerCall>(&call)) {
            server->AcceptInput();
        }
        return std::get<payload::Payload>(std::move(result));
    }

    void Send(TaskOutcome outcome)
    {
        CallbackTail tail(*this);
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto* server = std::get_if<ServerCall>(&call);
            if (!server || IsClosing() || !server->ClaimResult()) {
                return;
            }
        }
        try {
            Frame frame;
            const auto report = Metadata(outcome);
            contract.ValidateReport(report);
            protocol::WriteTaskReport(contract.Request().requestId, report, frame.mutable_outcome());
            if (!outcome.IsSucceeded()) {
                ObserveResult(report);
                if (!WriteControl(frame, WriteKind::kResultTerminal)) {
                    Fail("失败结果写出失败");
                }
                return;
            }
            auto& success = std::get<TaskSuccess>(outcome.value);
            if (success.result.ByteSize() > contract.Request().maxResultSize) {
                Fail("结果超过实例固定上限", ExecutionCode::kExecutionFailed);
                return;
            }
            ObserveResult(report);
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
            if (state->closed || bytes > state->options.maxOutgoingSize - state->outgoingSize) {
                throw std::runtime_error("待发送载荷真实字节容量不足");
            }
            output->size = bytes;
            state->outgoingSize += bytes;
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
                       Clock::now() < contract.Request().deadline) {
                    state->changed.wait_until(lock, WallDeadline(contract.Request().deadline));
                }
                if (state->closed || IsClosing() || Clock::now() >= contract.Request().deadline) {
                    throw std::runtime_error("等待流发送容量时已停止或超期");
                }
                ++state->senders;
                sender = true;
            }
            const auto bodySize = output->size;
            if (!IsClient()) {
                Frame header;
                header.mutable_result()->set_length(bodySize);
                if (!WriteControl(header)) {
                    throw std::runtime_error("发送结果头失败");
                }
            }
            const auto inMemory = output->payload.IsMemory();
            const auto original = inMemory ? output->payload.MemoryBytes() : std::string_view{};
            std::vector<char> buffer(inMemory ? 0 : std::min(payload::kChunkBytes, bodySize));
            std::size_t offset = 0;
            while (offset < bodySize) {
                const auto length = std::min(payload::kChunkBytes, bodySize - offset);
                std::string_view bytes;
                if (inMemory) {
                    // Outgoing 保持正文，下面将其直接借给 IOBuf，不建立第二份正文缓冲。
                    bytes = original.substr(offset, length);
                } else {
                    std::size_t received = 0;
                    std::string error;
                    if (!output->payload.Read(offset, buffer.data(), length, received, error) || received != length) {
                        throw std::runtime_error("读取发送载荷失败：" + error);
                    }
                    bytes = std::string_view(buffer.data(), received);
                }
                butil::IOBuf packet;
                packet.append(&kDataTag, 1);
                if (inMemory) {
                    // 最后一个库内 IOBuf 释放后才释放原文及租约；仅捕获发送源，不反向拥有 Session。
                    if (packet.append_user_data(const_cast<char*>(bytes.data()), bytes.size(), [owner = output](void*) {
                            static_cast<void>(owner);
                        }) != 0) {
                        throw std::runtime_error("建立零复制发送块失败");
                    }
                } else {
                    packet.append(bytes.data(), bytes.size());
                }
                if (!Write(packet)) {
                    throw std::runtime_error("发送载荷块失败");
                }
                offset += bytes.size();
            }
            const auto& terminal = output->terminal;
            if (terminal) {
                if (!WriteControl(*terminal, WriteKind::kResultTerminal)) {
                    throw std::runtime_error("发送完整结果通知失败");
                }
            } else {
                Frame finished;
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

    void ProcessDataFrame(const butil::IOBuf& packet)
    {
        if (packet.size() - 1 > payload::kChunkBytes) {
            throw std::invalid_argument("流正文块超过上限");
        }
        std::lock_guard<std::mutex> lock(mutex);
        auto* receiving = CurrentReceiving();
        if (!receiving || IsClosing()) {
            throw std::invalid_argument("流正文没有有效载荷头或已经结束");
        }
        // packet 在同步 Write 返回前保持有效；本地视图去掉类型字节后直接消费原分块。
        auto body = packet;
        body.pop_front(1);
        if (body.empty()) {
            if (auto failure = receiving->receiver.Write({})) {
                throw std::runtime_error(failure->message);
            }
        }
        for (std::size_t index = 0; index < body.backing_block_num(); ++index) {
            const auto block = body.backing_block(index);
            if (auto failure = receiving->receiver.Write(std::string_view(block.data(), block.size()))) {
                throw std::runtime_error(failure->message);
            }
        }
    }
    void ProcessServerControl(const Frame& frame)
    {
        if (frame.has_input_finished() && frame.input_finished()) {
            std::optional<TaskRequest> request;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (std::get<ServerCall>(call).IsRejectingInput()) {
                    return;
                }
                request.emplace(
                    TaskRequest{contract.Request().requestId, contract.Selection().operation, FinishReceiving()}
                );
            }
            Frame accepted;
            accepted.set_input_accepted(true);
            if (!WriteControl(accepted)) {
                throw std::runtime_error("输入接纳确认写出失败");
            }
            CallbackTail tail(*this);
            const auto* callbacks = tail.Executor();
            // CallbackTail 已持有不可变角色快照，执行入口同步借用到本次调用返回。
            if (!callbacks || !callbacks->execute || IsClosing()) {
                return;
            }
            try {
                callbacks->execute(std::move(*request), [self = shared_from_this()](TaskOutcome outcome) {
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
            return;
        }
        if (frame.has_result_received() && frame.result_received()) {
            ConfirmResult();
            return;
        }
        throw std::invalid_argument("流控制事件与方向或阶段不匹配");
    }
    void ProcessClientControl(const Frame& frame)
    {
        if (frame.has_result()) {
            if (auto rejected = BeginReceive(frame.result().length())) {
                auto message = rejected->diagnostics;
                Complete({std::move(*rejected), std::move(message)});
                Close();
            }
            return;
        }
        if (frame.has_input_accepted() && frame.input_accepted()) {
            std::lock_guard<std::mutex> lock(mutex);
            std::get<ClientCall>(call).AcceptInput();
            return;
        }
        if (!frame.has_outcome()) {
            throw std::invalid_argument("流控制事件与方向或阶段不匹配");
        }
        PayloadEncoding selectedOutput;
        std::string selectedInstance;
        {
            std::lock_guard<std::mutex> lock(mutex);
            selectedOutput = contract.OutputEncoding();
            selectedInstance = contract.PluginInstanceId();
        }
        const auto& encoded = frame.outcome();
        auto decoded =
            protocol::ReadTaskReport(encoded, contract.Request().requestId, contract.Selection(), selectedOutput);
        if (auto* diagnostic = std::get_if<std::string>(&decoded)) {
            // 本地协议拒绝不代表接管远端结果，不能发送 result_received ACK。
            auto failure = TaskOutcome::Failed(
                ExecutionCode::kInstanceMismatch, std::move(*diagnostic), ExecutionFact::kMayContinue
            );
            Complete(std::move(failure));
            Close();
            return;
        }
        auto metadata = std::get<TaskReport>(std::move(decoded));
        if (!metadata.IsSucceeded()) {
            TaskOutcome outcome{std::get<ExecutionFailure>(metadata.value), metadata.message};
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!std::get<ClientCall>(call).Complete()) {
                    return;
                }
            }
            FinishReceived(std::move(metadata), std::move(outcome));
            return;
        }
        auto receipt = std::get<TaskDelivered>(metadata.value).receipt;
        if (!selectedInstance.empty() && receipt.pluginInstanceId != selectedInstance) {
            throw std::invalid_argument("流结果回执与冻结插件实例不匹配");
        }
        TaskOutcome outcome;
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto result = FinishReceiving();
            if (result.ByteSize() != std::get<TaskDelivered>(metadata.value).size) {
                throw std::invalid_argument("交付报告长度与完整接收正文不符");
            }
            outcome = {
                TaskSuccess{std::get<TaskDelivered>(metadata.value).encoding, std::move(result), std::move(receipt)},
                metadata.message
            };
            // 完整值与完成权同锁提交；取消先赢时不能再观察或确认被丢弃的结果。
            if (!std::get<ClientCall>(call).Complete()) {
                return;
            }
        }
        FinishReceived(std::move(metadata), std::move(outcome));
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
            if (IsResultAcknowledgement(packet)) {
                ConfirmResult();
            }
            return;
        }
        if (IsClosing()) {
            return;
        }
        if (Clock::now() >= contract.Request().deadline) {
            // 完整接管 ACK 是既有交付事实，晚于计算期限到达不能改写已发终态元数据。
            // 输入和结果正文仍受原期限限制；确认合法阶段由 ServerCall 再核对。
            if (!IsClient() && IsResultAcknowledgement(packet)) {
                ConfirmResult();
                return;
            }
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
            ProcessDataFrame(packet);
            return;
        }
        if (tag != kControlTag || packet.size() - 1 > kMaxControlBytes) {
            throw std::invalid_argument("流控制帧类型或长度非法");
        }
        Frame frame;
        if (!ReadControlFrame(packet, frame)) {
            throw std::invalid_argument("流控制帧的版本或调用关联不匹配");
        }
        if (IsClient()) {
            ProcessClientControl(frame);
        } else {
            ProcessServerControl(frame);
        }
    }
    TaskReport ClassifyFailure(TaskReport report, const TaskStreamSourceCallbacks& callbacks)
    {
        try {
            if (callbacks.classifyFailure) {
                auto classified = callbacks.classifyFailure(report);
                if (!classified.IsSucceeded()) {
                    return classified;
                }
                ERRLOG("流失败政策不能制造成功结果，保留原失败事实");
            }
        } catch (...) {
            ERRLOG("流失败政策异常，保留原失败事实并继续收口");
        }
        return report;
    }
    void ObserveReceived(TaskReport report) noexcept
    {
        CallbackTail tail(*this);
        bool claimed = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            claimed = !std::exchange(resultReceivedNotified, true);
        }
        const auto* callbacks = tail.Source();
        try {
            if (claimed && callbacks && callbacks->resultReceived) {
                callbacks->resultReceived(std::move(report));
            }
        } catch (...) {
            ERRLOG("完整结果接管观察异常，仍交付原始结果");
        }
    }
    void Cancel()
    {
        CallbackTail tail(*this);
        std::optional<brpc::CallId> handshake;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (const auto* client = std::get_if<ClientCall>(&call)) {
                handshake = client->PendingHandshake();
            }
        }
        Fail("流式调用已取消", ExecutionCode::kCancelled);
        if (handshake) {
            brpc::StartCancel(*handshake);
        }
    }
    int on_received_messages(brpc::StreamId, butil::IOBuf* const messages[], std::size_t count) override
    {
        CallbackTail tail(*this);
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
        CallbackTail tail(*this);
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
        if (Clock::now() >= contract.Request().deadline) {
            Fail("流等待超过本跳期限", ExecutionCode::kTimeout);
        }
    }
    void on_closed(brpc::StreamId closedStream) override
    {
        CallbackTail tail(*this);
        if (transport.exchange(TransportPhase::kClosed) == TransportPhase::kClosed) {
            return;
        }
        auto keep = shared_from_this();
        bool claimed = false;
        auto code = ExecutionCode::kTransportFailure;
        std::shared_ptr<const RoleCallbacks> releasedCallbacks;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (auto* client = std::get_if<ClientCall>(&call)) {
                // 拒绝的具体事实由拥有型握手完成者交付；握手快照独立保持该责任。
                if (!client->IsHandshaking() || !client->PendingHandshake() ||
                    closedStream == brpc::INVALID_STREAM_ID) {
                    claimed = client->Complete();
                    if (claimed && Clock::now() >= contract.Request().deadline) {
                        code = ExecutionCode::kTimeout;
                    }
                }
            } else {
                std::get<ServerCall>(call).Close();
            }
            releasedCallbacks = std::move(roles);
        }
        const auto* source = tail.Source();
        if (claimed && source) {
            DeliverCompletion(source, TaskOutcome::Failed(code, "流关闭前未交付完整结果"));
        }
        try {
            if (tail.Snapshot()) {
                std::visit(
                    [](const auto& callbacks) {
                        if (callbacks.closed) {
                            callbacks.closed();
                        }
                    },
                    *tail.Snapshot()
                );
            }
        } catch (...) {
            ERRLOG("流关闭尾部通知异常，仍释放通信会话");
        }
        releasedCallbacks.reset();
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
    if (!selected.files || selected.maxSessions == 0 || selected.maxTransfers == 0 || selected.maxOutgoingSize == 0) {
        throw std::invalid_argument("流式任务需要有效文件存储、会话、传输和真实字节上限");
    }
}
TaskStream::~TaskStream()
{
    Close();
}

std::shared_ptr<TaskStream::Session> TaskStream::CreateClient(
    brpc::Controller& controller, StreamContract::Value contractValue, payload::Payload input,
    std::shared_ptr<const RoleCallbacks> callbackSnapshot
)
{
    const auto& callbacks = std::get<TaskStreamSourceCallbacks>(*callbackSnapshot);
    StreamContract contract(contractValue);
    contract.Validate(Clock::now());
    if (!callbacks.complete) {
        throw std::invalid_argument("流式来源缺少完成责任");
    }
    const auto request = contract.Request();
    if (input.ByteSize() > request.maxInputSize || Clock::now() >= request.deadline) {
        const auto code = Clock::now() >= request.deadline ? ExecutionCode::kTimeout : ExecutionCode::kInvalidArgument;
        Deliver(
            callbacks.complete,
            TaskOutcome::Failed(code, "输入长度超过接收上限或本跳期限已到", ExecutionFact::kNotStarted)
        );
        return {};
    }
    auto failureComplete = callbacks.complete;
    std::shared_ptr<Session::Impl> impl;
    try {
        impl = std::make_shared<Session::Impl>(
            m_state, std::move(contractValue), std::move(input), std::move(callbackSnapshot)
        );
        Session::Impl::CallbackTail tail(*impl);
        failureComplete = {};
        const auto inputSize = request.inputSize;
        // CreateClient 的合同接纳已确认长度存在；分析器不能跨 Validate 推断此前置。
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        WriteInputHeader(controller, *inputSize);
        if (!impl->Attach(controller, StreamAttachment::kCreate)) {
            return {};
        }
        return std::shared_ptr<Session>(new Session(std::move(impl)));
    } catch (...) {
        if (impl) {
            impl->Fail("来源流建立失败", ExecutionCode::kInternal);
        } else {
            Deliver(
                failureComplete,
                TaskOutcome::Failed(ExecutionCode::kInternal, "来源流建立失败", ExecutionFact::kNotStarted)
            );
        }
        return {};
    }
}
struct TaskStream::Handshake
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

    explicit Handshake(StreamContract::Value value)
        : contract(std::move(value))
    {
    }
    // 逆序析构先释放消息、Channel、政策和角色快照，最后归还真实握手计数。
    std::unique_ptr<HandshakePermit> rpcTail;
    const google::protobuf::MethodDescriptor* method = nullptr;
    std::shared_ptr<const Session::Impl::RoleCallbacks> callbackTail;
    std::shared_ptr<brpc::Channel> channel;
    brpc::Controller controller;
    std::unique_ptr<google::protobuf::Message> request;
    std::unique_ptr<google::protobuf::Message> response;
    StreamContract contract;
    std::function<TaskOutcome(int, std::string)> handshakeFailure;
    std::shared_ptr<Session> session;
    Clock::time_point startedAt;
    std::uint64_t requestedTimeout = 0;
    void Finish()
    {
        struct FinishTail
        {
            std::shared_ptr<Session> session;
            ~FinishTail()
            {
                std::lock_guard<std::mutex> lock(session->m_impl->mutex);
                std::get<Session::Impl::ClientCall>(session->m_impl->call).FinishHandshake();
            }
        } finishTail{session};
        if (controller.Failed()) {
            const bool deadlineExpired = Clock::now() >= contract.Request().deadline;
            if (deadlineExpired && !handshakeFailure) {
                session->RejectHandshake(TaskOutcome::Failed(ExecutionCode::kTimeout, "任务流握手超过冻结期限"));
            } else {
                session->m_impl->CompleteHandshakeFailure(
                    handshakeFailure, deadlineExpired ? brpc::ERPCTIMEDOUT : controller.ErrorCode(),
                    deadlineExpired ? "任务流握手超过冻结期限" : controller.ErrorText()
                );
                session->m_impl->Close();
            }
            return;
        }
        const auto failResponse = [this](std::string message) {
            if (handshakeFailure) {
                session->m_impl->CompleteHandshakeFailure(handshakeFailure, brpc::EREQUEST, std::move(message));
                session->m_impl->Close();
            } else {
                session->FailHandshake(std::move(message));
            }
        };
        const dcp::execution::ExecutionError* error = nullptr;
        const dcp::workflow::SelectedOperation* selected = nullptr;
        std::uint64_t remaining = 0;
        if (const auto* child = dynamic_cast<const dcp::workflow::ChildTaskResponse*>(response.get())) {
            if (child->has_error()) {
                error = &child->error();
            } else if (child->has_selected()) {
                selected = &child->selected();
                remaining = selected->remaining_timeout();
            }
        } else {
            const auto& bound = static_cast<const dcp::task::BoundTaskResponse&>(*response);
            if (bound.has_error()) {
                error = &bound.error();
            } else if (bound.has_remaining_timeout()) {
                remaining = bound.remaining_timeout();
            }
        }
        if (error) {
            ExecutionFailure failure;
            std::string message;
            if (!protocol::ReadExecutionError(*error, failure, message)) {
                failResponse("任务流握手返回非法错误");
                return;
            }
            session->RejectHandshake({std::move(failure), std::move(message)});
            return;
        }
        if (remaining == 0 || remaining > requestedTimeout ||
            remaining > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
            failResponse("握手缺少有效剩余期限或延长了原期限");
            return;
        }
        TaskStreamContract bound;
        if (selected) {
            auto decoded = protocol::ReadSelectedOperation(
                *selected, std::get<TaskStreamChildRequest>(contract.Copy()), startedAt, Clock::now(), requestedTimeout
            );
            if (auto* failure = std::get_if<TaskReport>(&decoded)) {
                TaskOutcome outcome;
                outcome.value = std::get<ExecutionFailure>(std::move(failure->value));
                outcome.message = std::move(failure->message);
                session->RejectHandshake(std::move(outcome));
                return;
            }
            bound = std::get<TaskStreamContract>(std::move(decoded));
        } else {
            bound = contract.Bound();
            bound.request.deadline = TightenTaskDeadline(bound.request.deadline, startedAt, remaining);
        }
        bool installed;
        {
            auto& impl = *session->m_impl;
            std::lock_guard<std::mutex> lock(impl.mutex);
            installed = std::get<Session::Impl::ClientCall>(impl.call).IsHandshaking() && !impl.IsClosing() &&
                        impl.contract.BindHandshake(std::move(bound), Clock::now());
        }
        if (!installed) {
            failResponse("握手合同与原请求或流阶段不一致");
            return;
        }
        session->StartInput();
    }
};

std::optional<std::size_t> TaskStream::ReadInputSize(
    const brpc::Controller& controller, std::size_t maxInputSize, std::string& error
)
{
    const auto& attachment = controller.request_attachment();
    Frame header;
    butil::IOBufAsZeroCopyInputStream input(attachment);
    if (attachment.empty() || attachment.size() > kMaxControlBytes || !header.ParseFromZeroCopyStream(&input) ||
        !header.has_input() || header.input().length() > maxInputSize ||
        header.input().length() > std::numeric_limits<std::size_t>::max()) {
        error = "建流请求缺少合法输入头或正文长度超过接收上限";
        return std::nullopt;
    }
    error.clear();
    return static_cast<std::size_t>(header.input().length());
}

std::shared_ptr<TaskStream::Session> TaskStream::Invoke(
    std::shared_ptr<brpc::Channel> channel, const google::protobuf::MethodDescriptor& method, BoundExecution execution,
    TaskStreamContract contract, TaskStreamSourceCallbacks callbacks
)
{
    contract.request.inputSize = execution.input.ByteSize();
    auto handshake = std::make_shared<Handshake>(std::move(contract));
    handshake->channel = std::move(channel);
    handshake->method = &method;
    auto request = std::make_unique<dcp::task::TaskAssignment>();
    protocol::WriteAssignment(execution.assignment, execution.deadline, request.get());
    handshake->request = std::move(request);
    return InvokeOwned(std::move(handshake), std::move(execution.input), std::move(callbacks));
}
std::shared_ptr<TaskStream::Session> TaskStream::Invoke(
    std::shared_ptr<brpc::Channel> channel, const std::string& requesterInstanceId, TaskStreamChildRequest child,
    payload::Payload input, TaskStreamSourceCallbacks callbacks
)
{
    child.request.inputSize = input.ByteSize();
    auto request = std::make_unique<dcp::workflow::ChildTaskHeader>();
    protocol::WriteChildMetadata(child, requesterInstanceId, child.caller.nodeInstanceId, request.get());
    auto handshake = std::make_shared<Handshake>(std::move(child));
    handshake->channel = std::move(channel);
    handshake->method = dcp::workflow::WorkflowService::descriptor()->FindMethodByName("InvokeChildStream");
    handshake->request = std::move(request);
    return InvokeOwned(std::move(handshake), std::move(input), std::move(callbacks));
}
std::shared_ptr<TaskStream::Session> TaskStream::InvokeOwned(
    std::shared_ptr<Handshake> handshake, payload::Payload input, TaskStreamSourceCallbacks callbacks
)
{
    auto failureComplete = callbacks.complete;
    try {
        auto contractValue = handshake->contract.Copy();
        const auto& method = *handshake->method;
        const bool child = std::holds_alternative<TaskStreamChildRequest>(contractValue);
        const auto* inputType =
            child ? dcp::workflow::ChildTaskHeader::descriptor() : dcp::task::TaskAssignment::descriptor();
        const auto* responseType =
            child ? dcp::workflow::ChildTaskResponse::descriptor() : dcp::task::BoundTaskResponse::descriptor();
        if (!handshake->channel || !handshake->request || handshake->request->GetDescriptor() != inputType ||
            method.input_type() != inputType || method.output_type() != responseType ||
            (!child && method.full_name() != "dcp.node.NodeExecutionService.PublishTask" &&
             method.full_name() != "dcp.task.PluginExecutionService.ExecuteTask") ||
            (child && method.full_name() != "dcp.workflow.WorkflowService.InvokeChildStream")) {
            throw std::invalid_argument("任务流握手 Channel、方法或消息合同无效");
        }
        handshake->rpcTail = std::make_unique<Handshake::HandshakePermit>(m_state, handshake->controller.call_id());
        if (child) {
            handshake->response = std::make_unique<dcp::workflow::ChildTaskResponse>();
            handshake->requestedTimeout =
                static_cast<const dcp::workflow::ChildTaskHeader&>(*handshake->request).remaining_timeout();
        } else {
            handshake->response = std::make_unique<dcp::task::BoundTaskResponse>();
            handshake->requestedTimeout =
                static_cast<const dcp::task::TaskAssignment&>(*handshake->request).remaining_timeout();
        }
        handshake->handshakeFailure = std::exchange(callbacks.handshakeFailure, {});
        handshake->startedAt = Clock::now();
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   handshake->contract.Request().deadline - handshake->startedAt
        )
                                   .count();
        const auto channelTimeout = handshake->channel->options().timeout_ms;
        const auto rpcTimeout = channelTimeout > 0 ? std::min<std::int64_t>(remaining, channelTimeout) : remaining;
        const auto rpcTimeoutMs = static_cast<int>(std::max<std::int64_t>(1, rpcTimeout));
        handshake->controller.set_timeout_ms(rpcTimeoutMs);
        handshake->controller.set_max_retry(0);
        handshake->controller.set_backup_request_ms(-1);
        handshake->callbackTail =
            std::make_shared<const RoleCallbacks>(std::in_place_type<TaskStreamSourceCallbacks>, std::move(callbacks));
        handshake->session =
            CreateClient(handshake->controller, std::move(contractValue), std::move(input), handshake->callbackTail);
        if (!handshake->session) {
            return {};
        }
        {
            std::lock_guard<std::mutex> lock(handshake->session->m_impl->mutex);
            std::get<Session::Impl::ClientCall>(handshake->session->m_impl->call)
                .RegisterHandshake(handshake->controller.call_id());
        }
        std::unique_ptr<google::protobuf::Closure> completion(brpc::NewCallback<std::shared_ptr<Handshake>>(
            // NewCallback 在函数返回后自释放；所有异常必须在边界隔离，确保回调及握手尾部归还。
            // NOLINTNEXTLINE(performance-unnecessary-value-param): NewCallback 要求按值接收绑定参数。
            [](std::shared_ptr<Handshake> pending) noexcept {
                try {
                    pending->Finish();
                } catch (...) {
                    try {
                        pending->session->FailHandshake("任务流握手回调发生异常");
                    } catch (...) {
                        ERRLOG("任务流握手异常收尾失败，仍释放握手回调");
                    }
                }
            },
            handshake
        ));
        auto session = handshake->session;
        // 发起者与完成闭包共同覆盖可能立即执行的 RPC 及其回调尾部。
        handshake->channel->CallMethod(
            &method, &handshake->controller, handshake->request.get(), handshake->response.get(), completion.release()
        );
        return session;
    } catch (const std::exception& error) {
        const auto message = "无法发起任务流：" + std::string(error.what());
        if (handshake && handshake->session) {
            handshake->session->FailHandshake(message);
        } else {
            Deliver(
                failureComplete, TaskOutcome::Failed(ExecutionCode::kInternal, message, ExecutionFact::kNotStarted)
            );
        }
    }
    return {};
}
std::shared_ptr<TaskStream::Session> TaskStream::Accept(
    brpc::Controller& controller, TaskStreamContract contract, TaskStreamExecutorCallbacks callbacks,
    TaskReport* rejection
)
{
    return CreateExecutor(controller, std::move(contract), std::move(callbacks), StreamAttachment::kAccept, rejection);
}
std::shared_ptr<TaskStream::Session> TaskStream::CreateExecutor(
    brpc::Controller& controller, TaskStreamContract contract, TaskStreamExecutorCallbacks callbacks,
    StreamAttachment attachment, TaskReport* rejection
)
{
    ValidateContract(contract, Clock::now());
    if (!callbacks.execute) {
        throw std::invalid_argument("执行流缺少完整输入的执行责任");
    }
    if (rejection) {
        *rejection = TaskReport::Failed(ExecutionCode::kUnavailable, "执行流容量不足或建立失败");
        rejection->ConfirmNotStarted();
    }
    if (Clock::now() >= contract.request.deadline) {
        if (rejection) {
            *rejection = TaskReport::Failed(ExecutionCode::kTimeout, "执行流接纳时期限已到");
            rejection->ConfirmNotStarted();
        }
        return {};
    }
    auto impl = std::make_shared<Session::Impl>(m_state, std::move(contract), std::move(callbacks));
    Session::Impl::CallbackTail tail(*impl);
    try {
        const auto inputSize = impl->contract.Request().inputSize;
        // CreateExecutor 的合同接纳已确认长度存在，移动合同不改变该缓存。
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        if (auto failure = impl->BeginReceive(*inputSize)) {
            if (rejection) {
                failure->fact = ExecutionFact::kNotStarted;
                *rejection = {std::move(*failure), "流输入准入拒绝"};
            }
            return {};
        }
    } catch (const std::exception& error) {
        if (rejection) {
            *rejection =
                TaskReport::Failed(ExecutionCode::kTransportFailure, "流接收失败：" + std::string(error.what()));
            rejection->ConfirmNotStarted();
        }
        return {};
    }
    if (!impl->Attach(controller, attachment)) {
        return {};
    }
    return std::shared_ptr<Session>(new Session(std::move(impl)));
}
bool TaskStream::AcceptRejected(brpc::Controller& controller, std::chrono::steady_clock::time_point deadline)
{
    TaskStreamContract contract;
    contract.request.deadline = deadline;
    auto impl = std::make_shared<Session::Impl>(m_state, std::move(contract), TaskStreamExecutorCallbacks{});
    Session::Impl::CallbackTail tail(*impl);
    if (!impl->Attach(controller, StreamAttachment::kAccept)) {
        return false;
    }
    // RPC 回复携带拒绝原因；这里只保活流身份，直到来源读取回复后关闭，或原期限到达。
    // 复用失败排空阶段，所有后续帧均不能建立正文接收器或进入 execute。
    {
        std::lock_guard<std::mutex> lock(impl->mutex);
        std::get<Session::Impl::ServerCall>(impl->call).RejectInput();
        impl->failureDrainDeadline = deadline;
        impl->transport.store(Session::Impl::TransportPhase::kFailing);
    }
    return true;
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
    for (const auto& session : closing) {
        if (session->IsClient()) {
            session->Fail("任务流正在关闭", ExecutionCode::kStopping);
        } else {
            session->Close();
        }
    }
    for (const auto id : handshakes) {
        brpc::StartCancel(id);
    }
}
bool TaskStream::WaitDrained(std::chrono::milliseconds timeout)
{
    const auto deadline = Clock::now() + timeout;
    std::unique_lock<bthread::Mutex> lock(m_state->mutex);
    while (!m_state->sessions.empty() || !m_state->handshakes.empty() || m_state->workers != 0 ||
           m_state->callbackTails != 0 || m_state->outgoingSize != 0) {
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
        m_state->sessions.size(), m_state->senders, m_state->receivers, m_state->outgoingSize,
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
bool TaskStream::Session::BindContract(TaskStreamContract contract)
{
    Impl::CallbackTail tail(*m_impl);
    const auto now = Clock::now();
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto* client = std::get_if<Impl::ClientCall>(&m_impl->call);
    const bool handshaking = client ? client->IsHandshaking() : std::get<Impl::ServerCall>(m_impl->call).CanReceive();
    return handshaking && !m_impl->IsClosing() && m_impl->contract.Bind(std::move(contract), now);
}
void TaskStream::Session::StartInput()
{
    Impl::CallbackTail tail(*m_impl);
    std::optional<payload::Payload> source;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        auto* client = std::get_if<Impl::ClientCall>(&m_impl->call);
        if (!client) {
            return;
        }
        if (!m_impl->IsClosing() && m_impl->contract.IsBound()) {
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
    Impl::CallbackTail tail(*m_impl);
    m_impl->Complete(TaskOutcome::Failed(ExecutionCode::kTransportFailure, std::move(message)));
    m_impl->Close();
}

void TaskStream::Session::RejectHandshake(TaskOutcome failure)
{
    Impl::CallbackTail tail(*m_impl);
    if (failure.IsSucceeded()) {
        failure = TaskOutcome::Failed(ExecutionCode::kInternal, "握手拒绝不能包含成功结果", ExecutionFact::kNotStarted);
    }
    m_impl->Complete(std::move(failure));
    m_impl->Close();
}

void TaskStream::Session::Cancel()
{
    m_impl->Cancel();
}

std::function<void()> TaskStream::Session::Cancellation() const
{
    return [weak = std::weak_ptr<Impl>(m_impl)] {
        if (const auto impl = weak.lock()) {
            impl->Cancel();
        }
    };
}
}  // namespace dcp

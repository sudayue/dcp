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
#include "contracts/ValueFormat.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "task_execution.pb.h"
#include "workflow.pb.h"

namespace dcp {
namespace {
using Clock = std::chrono::steady_clock;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionFact;
using execution_contract::ExecutionFailure;
using execution_contract::ExecutionOutcome;
using Frame = task::v12::TaskStreamFrame;
constexpr unsigned char kDataTag = 0;
constexpr unsigned char kControlTag = 1;
constexpr std::size_t kMaxControlBytes = 128 * 1024;
constexpr std::int64_t kDeadlinePollMs = 20;
// 只延续超时失败通知的通信尾部，不延长执行或成功交付期限；外部 Close 可立即结束。
constexpr auto kFailureDrainGrace = std::chrono::milliseconds(50);

void WriteInputHeader(brpc::Controller& controller, std::size_t size)
{
    Frame header;
    header.mutable_input()->set_length(size);
    controller.request_attachment().clear();
    controller.request_attachment().append(header.SerializeAsString());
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
void Deliver(const TaskReportDone& done, TaskReport report) noexcept
{
    if (!done) {
        return;
    }
    try {
        done(std::move(report));
    } catch (...) {
        ERRLOG("流中转交付观察通知异常，仍通知其他观察者");
    }
}
void ValidateRequest(const TaskStreamRequest& request, Clock::time_point now)
{
    if (request.requestId.empty() || request.requestId.size() > 128 || request.maxInputSize == 0) {
        throw std::invalid_argument("流式调用的关联或输入接收上限无效");
    }
    if (request.deadline > now + std::chrono::milliseconds(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("流式调用期限超过通信支持范围");
    }
}
void ValidateContract(const TaskStreamContract& contract, Clock::time_point now)
{
    ValidateRequest(contract.request, now);
    if (contract.request.maxResultSize == 0 || !contract.request.inputSize ||
        ValidatePluginRelease(contract.selection.release) || !IsValidIdentifier(contract.selection.operation) ||
        ValidatePayloadEncoding(contract.inputEncoding) || ValidatePayloadEncoding(contract.outputEncoding) ||
        !IsValidUuid(contract.pluginInstanceId)) {
        throw std::invalid_argument("流式调用的绑定发布、编码或插件实例无效");
    }
}
void ValidateChildRequest(const TaskStreamChildRequest& child, Clock::time_point now)
{
    ValidateRequest(child.request, now);
    if (!IsValidIdentifier(child.operation.pluginId) || !IsValidIdentifier(child.operation.operation) ||
        !child.request.inputSize) {
        throw std::invalid_argument("子调用缺少逻辑目标或完整输入长度");
    }
}
bool SameRequest(const TaskStreamRequest& left, const TaskStreamRequest& right)
{
    return left.requestId == right.requestId && left.inputSize == right.inputSize &&
           left.maxInputSize == right.maxInputSize && left.maxResultSize == right.maxResultSize &&
           left.deadline == right.deadline;
}
bool SameContract(const TaskStreamContract& left, const TaskStreamContract& right)
{
    return SameRequest(left.request, right.request) && left.selection == right.selection &&
           left.inputEncoding == right.inputEncoding && left.outputEncoding == right.outputEncoding &&
           left.pluginInstanceId == right.pluginInstanceId;
}

/** @brief 发布完整的握手合同快照；variant 替换是同一事务，发送/回调读取不借用正在替换的分支。 */
class StreamContract
{
public:
    using Value = std::variant<TaskStreamChildRequest, TaskStreamContract>;
    explicit StreamContract(Value value)
        : m_value(std::make_shared<const Value>(std::move(value)))
    {
    }
    StreamContract(const StreamContract& other)
        : m_value(other.Snapshot())
    {
    }
    TaskStreamRequest Request() const
    {
        return std::visit([](const auto& value) { return value.request; }, *Snapshot());
    }
    PluginSelection Selection() const
    {
        const auto value = Snapshot();
        if (const auto* bound = std::get_if<TaskStreamContract>(value.get())) {
            return bound->selection;
        }
        // 未绑定时只可能编码/读取失败，失败分支不使用精确选择。
        return {};
    }
    PayloadEncoding InputEncoding() const
    {
        const auto value = Snapshot();
        if (const auto* bound = std::get_if<TaskStreamContract>(value.get())) {
            return bound->inputEncoding;
        }
        return PayloadEncoding::kUnspecified;
    }
    PayloadEncoding OutputEncoding() const
    {
        const auto value = Snapshot();
        const auto* bound = std::get_if<TaskStreamContract>(value.get());
        return bound ? bound->outputEncoding : PayloadEncoding::kUnspecified;
    }
    std::string PluginInstanceId() const
    {
        const auto value = Snapshot();
        const auto* bound = std::get_if<TaskStreamContract>(value.get());
        return bound ? bound->pluginInstanceId : std::string{};
    }
    bool IsBound() const { return std::holds_alternative<TaskStreamContract>(*Snapshot()); }
    TaskStreamContract Bound() const { return std::get<TaskStreamContract>(*Snapshot()); }
    Value Copy() const { return *Snapshot(); }
    void Validate(Clock::time_point now) const
    {
        const auto value = Snapshot();
        if (const auto* bound = std::get_if<TaskStreamContract>(value.get())) {
            ValidateContract(*bound, now);
        } else {
            ValidateChildRequest(std::get<TaskStreamChildRequest>(*value), now);
        }
    }
    /** @brief 调用方持有会话阶段锁；纯合同校验成功后整体发布，不产生部分绑定状态。 */
    bool Bind(TaskStreamContract bound, Clock::time_point now)
    {
        try {
            ValidateContract(bound, now);
        } catch (const std::invalid_argument&) {
            return false;
        }
        const auto value = Snapshot();
        if (const auto* current = std::get_if<TaskStreamContract>(value.get())) {
            return SameContract(*current, bound);
        }
        const auto& child = std::get<TaskStreamChildRequest>(*value);
        if (bound.request.requestId != child.request.requestId || bound.request.inputSize != child.request.inputSize ||
            bound.request.deadline > child.request.deadline ||
            child.operation.pluginId != bound.selection.release.pluginId ||
            child.operation.operation != bound.selection.operation) {
            return false;
        }
        std::atomic_store(&m_value, std::make_shared<const Value>(std::move(bound)));
        return true;
    }

private:
    std::shared_ptr<const Value> Snapshot() const { return std::atomic_load(&m_value); }
    std::shared_ptr<const Value> m_value;
};
TaskReport Metadata(const TaskOutcome& outcome)
{
    if (const auto* success = std::get_if<TaskSuccess>(&outcome.value)) {
        return {
            TaskDelivered{success->resultEncoding, success->result.ByteSize(), success->receipt},
            outcome.message.substr(0, protocol::v12::kMaxMessageBytes)
        };
    }
    const auto& failure = std::get<ExecutionFailure>(outcome.value);
    return {
        ExecutionFailure::Create(
            failure.code, failure.diagnostics.substr(0, protocol::v12::kMaxDiagnosticBytes), failure.externalCode,
            failure.fact
        ),
        outcome.message.substr(0, protocol::v12::kMaxMessageBytes)
    };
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
        PayloadEncoding schema;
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
        options.idle_timeout_ms = std::max<std::int64_t>(
            1, std::min(
                   kDeadlinePollMs,
                   std::chrono::duration_cast<std::chrono::milliseconds>(contract.Request().deadline - Clock::now())
                       .count()
               )
        );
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

    Frame Control() const
    {
        Frame frame;

        return frame;
    }
    bool Write(const butil::IOBuf& packet, bool completeResult = false)
    {
        while (!IsClosing() && Clock::now() < contract.Request().deadline) {
            int result;
            if (completeResult) {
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
    bool WriteControl(const Frame& frame, bool completeResult = false) { return Write(Packet(frame), completeResult); }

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
        const auto* callbacks = tail.Source();
        if (claimed && callbacks) {
            Deliver(callbacks->complete, std::move(outcome));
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
        if (code == ExecutionCode::kTransportFailure && Clock::now() >= contract.Request().deadline) {
            code = ExecutionCode::kTimeout;
        }
        bool confirmTimeout = false;
        bool preserveSentResult = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            confirmTimeout = !IsClient() && code == ExecutionCode::kTimeout;
            preserveSentResult = confirmTimeout && std::get<ServerCall>(call).IsWaitingConfirmation();
            const auto next = confirmTimeout ? TransportPhase::kFailing : TransportPhase::kClosing;
            failureDrainDeadline = Clock::now() + kFailureDrainGrace;
            auto expected = TransportPhase::kOpen;
            if (!transport.compare_exchange_strong(expected, next)) {
                return;
            }
        }
        state->changed.notify_all();
        if (preserveSentResult) {
            // 完整终态已写出，期限只收敛有限确认尾部，不能改写为新的失败候选。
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
                auto frame = Control();
                auto failure = TaskOutcome::Failed(code, message, fact);
                const auto report = Metadata(failure);
                protocol::v12::WriteTaskReport(
                    contract.Request().requestId, contract.Selection(), contract.OutputEncoding(), {}, report,
                    frame.mutable_outcome()
                );
                ObserveResult(report);
                if (brpc::StreamWrite(streamId.load(), Packet(frame)) == 0 && confirmTimeout) {
                    return;
                }
            } catch (...) {
                ERRLOG("流式失败通知编码异常");
            }
        }
        auto failed = TaskReport::Failed(code, std::move(message), {}, {}, true);
        if (IsClient()) {
            failed = ClassifyFailure(std::move(failed));
        }
        Complete({std::get<ExecutionFailure>(std::move(failed.value)), std::move(failed.message)});
        Close();
    }

    std::optional<ExecutionFailure> BeginReceive(std::uint64_t length)
    {
        PayloadEncoding expected;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const bool ready = std::visit([](const auto& endpoint) { return endpoint.CanReceive(); }, call);
            if (!ready) {
                throw std::invalid_argument("重复或乱序的载荷头");
            }
            expected = IsClient() ? contract.OutputEncoding() : contract.InputEncoding();
        }
        const auto schema = expected;
        const auto request = contract.Request();
        const auto limit = IsClient() ? request.maxResultSize : request.maxInputSize;
        // 输入长度已在建流 RPC 边界解析；只有线上新到达的结果头需要校验长度。
        if (IsClient() && (length > limit || length > std::numeric_limits<std::size_t>::max())) {
            throw std::invalid_argument("结果头超过实例固定上限");
        }
        // 快照覆盖可重入的准入及接收工厂，真实关闭不清空正在使用的函数对象。
        CallbackTail tail(*this);
        const auto* executor = tail.Executor();
        const auto* source = tail.Source();
        if (executor && executor->admitInput) {
            if (auto rejection = executor->admitInput(static_cast<std::size_t>(length))) {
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
            (source && source->receiveResult)
                ? source->receiveResult(std::move(schema), static_cast<std::size_t>(length))
                : payload::PayloadReceiver::Begin(static_cast<std::size_t>(length), limit, *state->options.files);
        if (const auto* failure = std::get_if<storage::FileFailure>(&started)) {
            const auto code = failure->code == storage::FileCode::kCapacity ? ExecutionCode::kUnavailable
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
            auto frame = Control();
            const auto report = Metadata(outcome);
            protocol::v12::WriteTaskReport(
                contract.Request().requestId, contract.Selection(), contract.OutputEncoding(),
                contract.PluginInstanceId(), report, frame.mutable_outcome()
            );
            if (!outcome.IsSucceeded()) {
                ObserveResult(report);
                if (!WriteControl(frame, /*完整终态=*/true)) {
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
            Queue(success.resultEncoding, std::move(success.result), std::move(frame));
        } catch (const std::exception& error) {
            Fail("流结果提交异常：" + std::string(error.what()), ExecutionCode::kInternal);
        }
    }
    void Queue(PayloadEncoding schema, payload::Payload source, std::optional<Frame> terminal = std::nullopt)
    {
        auto output = std::make_shared<Outgoing>();
        output->state = state;
        output->schema = std::move(schema);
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
            if (!IsClient()) {
                auto header = Control();
                header.mutable_result()->set_length(output->payload.ByteSize());
                if (!WriteControl(header)) {
                    throw std::runtime_error("发送结果头失败");
                }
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
                if (!WriteControl(*terminal, /*完整终态=*/true)) {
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

                confirmation.has_result_received() && confirmation.result_received()) {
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
            if (!IsClient() && !packet.empty() && packet.size() <= kMaxControlBytes + 1) {
                unsigned char tag;
                packet.copy_to(&tag, 1);
                if (tag == kControlTag) {
                    const auto bytes = packet.to_string();
                    Frame confirmation;
                    if (confirmation.ParseFromArray(bytes.data() + 1, static_cast<int>(bytes.size() - 1)) &&
                        confirmation.has_result_received() && confirmation.result_received()) {
                        ConfirmResult();
                        return;
                    }
                }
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
        if (!frame.ParseFromString(bytes)) {
            throw std::invalid_argument("流控制帧的版本或调用关联不匹配");
        }
        if (IsClient() && frame.has_result()) {
            if (auto rejected = BeginReceive(frame.result().length())) {
                auto message = rejected->diagnostics;
                Complete({std::move(*rejected), std::move(message)});
                Close();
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
                request.emplace(
                    TaskRequest{contract.Request().requestId, contract.Selection().operation, FinishReceiving()}
                );
            }
            auto accepted = Control();
            accepted.set_input_accepted(true);
            if (!WriteControl(accepted)) {
                throw std::runtime_error("输入接纳确认写出失败");
            }
            CallbackTail tail(*this);
            const auto* callbacks = tail.Executor();
            Execute start = callbacks ? callbacks->execute : Execute{};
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
            ConfirmResult();
            return;
        }
        if (IsClient() && frame.has_outcome()) {
            PayloadEncoding selectedOutput;
            std::string selectedInstance;
            {
                std::lock_guard<std::mutex> lock(mutex);
                selectedOutput = contract.OutputEncoding();
                selectedInstance = contract.PluginInstanceId();
            }
            const auto& encoded = frame.outcome();
            auto reportStatus = protocol::v12::TaskReportReadStatus::kInvalid;
            auto metadata = protocol::v12::ReadTaskReport(
                encoded, contract.Request().requestId, contract.Selection(), selectedOutput, &reportStatus
            );
            if (!metadata.IsSucceeded()) {
                metadata = ClassifyFailure(std::move(metadata));
                if (reportStatus == protocol::v12::TaskReportReadStatus::kValid) {
                    ObserveReceived(metadata);
                    auto received = Control();
                    received.set_result_received(true);
                    WriteControl(received);
                }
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
                if (result->ByteSize() != std::get<TaskDelivered>(metadata.value).size) {
                    throw std::invalid_argument("交付报告长度与完整接收正文不符");
                }
            }
            auto acknowledged = Control();
            acknowledged.set_result_received(true);
            // 本地提交已经成立；确认丢失不回滚拥有数据，也不重执行。
            ObserveReceived(metadata);
            WriteControl(acknowledged);
            Complete(TaskOutcome::Succeeded(
                std::get<TaskDelivered>(metadata.value).encoding, std::move(*result), std::move(metadata.message),
                std::move(receipt)
            ));
            Close();
            return;
        }
        throw std::invalid_argument("流控制事件与方向或阶段不匹配");
    }
    TaskReport ClassifyFailure(TaskReport report)
    {
        CallbackTail tail(*this);
        const auto* callbacks = tail.Source();
        try {
            if (callbacks && callbacks->classifyFailure) {
                return callbacks->classifyFailure(report);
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
            if (!resultReceivedNotified) {
                resultReceivedNotified = true;
                claimed = true;
            }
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
        std::shared_ptr<const RoleCallbacks> releasedCallbacks;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (auto* client = std::get_if<ClientCall>(&call)) {
                // 拒绝的具体事实由拥有型握手完成者交付；握手快照独立保持该责任。
                if (!client->IsHandshaking() || !client->PendingHandshake() ||
                    closedStream == brpc::INVALID_STREAM_ID) {
                    claimed = client->Complete();
                }
            } else {
                std::get<ServerCall>(call).Close();
            }
            releasedCallbacks = std::move(roles);
        }
        const auto* source = tail.Source();
        if (claimed && source) {
            const auto code = Clock::now() >= contract.Request().deadline ? ExecutionCode::kTimeout
                                                                          : ExecutionCode::kTransportFailure;
            Deliver(source->complete, TaskOutcome::Failed(code, "流关闭前未交付完整结果"));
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

std::shared_ptr<TaskStream::Session> TaskStream::Create(
    brpc::Controller& controller, TaskStreamContract contract, payload::Payload input,
    TaskStreamSourceCallbacks callbacks
)
{
    contract.request.inputSize = input.ByteSize();
    auto snapshot =
        std::make_shared<const RoleCallbacks>(std::in_place_type<TaskStreamSourceCallbacks>, std::move(callbacks));
    return CreateClient(controller, std::move(contract), std::move(input), std::move(snapshot));
}
std::shared_ptr<TaskStream::Session> TaskStream::CreateClient(
    brpc::Controller& controller, StreamContract::Value contractValue, payload::Payload input,
    std::shared_ptr<const RoleCallbacks> callbackSnapshot, StreamAttachment attachment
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
        if (!inputSize.has_value()) {
            throw std::invalid_argument("来源流缺少输入长度缓存");
        }
        WriteInputHeader(controller, *inputSize);
        if (!impl->Attach(controller, attachment)) {
            return {};
        }
        return std::shared_ptr<Session>(new Session(std::move(impl)));
    } catch (...) {
        if (impl) {
            impl->Fail("来源流建立失败", ExecutionCode::kInternal);
        } else {
            Deliver(
                std::move(failureComplete),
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
            if (Clock::now() >= contract.Request().deadline) {
                session->RejectHandshake(TaskOutcome::Failed(ExecutionCode::kTimeout, "任务流握手超过冻结期限"));
            } else if (handshakeFailure) {
                session->RejectHandshake(handshakeFailure(controller.ErrorCode(), controller.ErrorText()));
            } else {
                session->FailHandshake("任务流握手 RPC 失败：" + controller.ErrorText());
            }
            return;
        }
        const execution::v12::ExecutionError* error = nullptr;
        const workflow::v12::SelectedOperation* selected = nullptr;
        std::uint64_t remaining = 0;
        if (const auto* child = dynamic_cast<const workflow::v12::ChildTaskResponse*>(response.get())) {
            if (child->has_error()) {
                error = &child->error();
            } else if (child->has_selected()) {
                selected = &child->selected();
                remaining = selected->remaining_timeout();
            }
        } else {
            const auto& bound = static_cast<const task::v12::BoundTaskResponse&>(*response);
            if (bound.has_error()) {
                error = &bound.error();
            } else if (bound.has_remaining_timeout()) {
                remaining = bound.remaining_timeout();
            }
        }
        if (error) {
            ExecutionFailure failure;
            std::string message;
            if (!protocol::v12::ReadExecutionError(*error, failure, message)) {
                session->FailHandshake("任务流握手返回非法错误");
                return;
            }
            session->RejectHandshake({std::move(failure), std::move(message)});
            return;
        }
        if (remaining == 0 || remaining > requestedTimeout ||
            remaining > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
            session->FailHandshake("握手缺少有效剩余期限或延长了原期限");
            return;
        }
        auto bound = selected ? TaskStreamContract{} : contract.Bound();
        if (selected) {
            const auto inputEncoding = protocol::v12::ReadPayloadEncoding(selected->input_encoding());
            const auto outputEncoding = protocol::v12::ReadPayloadEncoding(selected->output_encoding());
            if (!inputEncoding || !outputEncoding || selected->max_result_size() == 0 ||
                selected->max_result_size() > std::numeric_limits<std::size_t>::max()) {
                session->FailHandshake("子调用握手编码或实例固定结果上限无效");
                return;
            }
            bound.request = contract.Request();
            bound.request.maxResultSize = static_cast<std::size_t>(selected->max_result_size());
            bound.request.deadline = std::min(bound.request.deadline, startedAt + std::chrono::milliseconds(remaining));
            bound.selection = {
                {selected->target().plugin_id(), selected->target().exact_version()}, selected->target().operation()
            };
            bound.inputEncoding = *inputEncoding;
            bound.outputEncoding = *outputEncoding;
            bound.pluginInstanceId = selected->plugin_instance_id();
        }
        if (!session->BindContract(std::move(bound))) {
            session->FailHandshake("握手合同与原请求或流阶段不一致");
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
    if (attachment.empty() || attachment.size() > kMaxControlBytes || !header.ParseFromString(attachment.to_string()) ||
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
    auto request = std::make_unique<task::v12::TaskAssignment>();
    protocol::v12::WriteAssignment(execution.assignment, execution.deadline, request.get());
    handshake->request = std::move(request);
    return InvokeOwned(std::move(handshake), std::move(execution.input), std::move(callbacks));
}
std::shared_ptr<TaskStream::Session> TaskStream::Invoke(
    std::shared_ptr<brpc::Channel> channel, const google::protobuf::MethodDescriptor& method,
    workflow::v12::ChildTaskHeader request, payload::Payload input, TaskStreamSourceCallbacks callbacks
)
{
    std::string error;
    auto child = protocol::v12::ReadChildMetadata(request, Clock::now(), error);
    if (!child) {
        Deliver(
            callbacks.complete,
            TaskOutcome::Failed(ExecutionCode::kInvalidArgument, std::move(error), ExecutionFact::kNotStarted)
        );
        return {};
    }
    child->request.inputSize = input.ByteSize();
    auto handshake = std::make_shared<Handshake>(std::move(*child));
    handshake->channel = std::move(channel);
    handshake->method = &method;
    handshake->request = std::make_unique<workflow::v12::ChildTaskHeader>(std::move(request));
    return InvokeOwned(std::move(handshake), std::move(input), std::move(callbacks));
}
std::shared_ptr<TaskStream::Session> TaskStream::InvokeOwned(
    std::shared_ptr<Handshake> handshake, payload::Payload input, TaskStreamSourceCallbacks callbacks
)
{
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
    auto failureComplete = callbacks.complete;
    try {
        auto contractValue = handshake->contract.Copy();
        const auto& method = *handshake->method;
        const bool child = std::holds_alternative<TaskStreamChildRequest>(contractValue);
        const auto* inputType =
            child ? workflow::v12::ChildTaskHeader::descriptor() : task::v12::TaskAssignment::descriptor();
        const auto* responseType =
            child ? workflow::v12::ChildTaskResponse::descriptor() : task::v12::BoundTaskResponse::descriptor();
        if (!handshake->channel || !handshake->request || handshake->request->GetDescriptor() != inputType ||
            method.input_type() != inputType || method.output_type() != responseType ||
            (!child && method.full_name() != "dcp.node.v12.NodeExecutionService.PublishTask" &&
             method.full_name() != "dcp.task.v12.PluginExecutionService.ExecuteTask") ||
            (child && method.full_name() != "dcp.workflow.v12.WorkflowService.InvokeChildStream")) {
            throw std::invalid_argument("任务流握手 Channel、方法或消息合同无效");
        }
        handshake->rpcTail = std::make_unique<Handshake::HandshakePermit>(m_state, handshake->controller.call_id());
        if (child) {
            handshake->response = std::make_unique<workflow::v12::ChildTaskResponse>();
            handshake->requestedTimeout =
                static_cast<const workflow::v12::ChildTaskHeader&>(*handshake->request).remaining_timeout();
        } else {
            handshake->response = std::make_unique<task::v12::BoundTaskResponse>();
            handshake->requestedTimeout =
                static_cast<const task::v12::TaskAssignment&>(*handshake->request).remaining_timeout();
        }
        handshake->handshakeFailure = std::exchange(callbacks.handshakeFailure, {});
        handshake->startedAt = Clock::now();
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   handshake->contract.Request().deadline - handshake->startedAt
        )
                                   .count();
        const auto channelTimeout = handshake->channel->options().timeout_ms;
        const auto rpcTimeout = channelTimeout > 0 ? std::min<std::int64_t>(remaining, channelTimeout) : remaining;
        handshake->controller.set_timeout_ms(static_cast<int>(std::max<std::int64_t>(1, rpcTimeout)));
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
        auto completion = std::make_unique<Completion>(handshake);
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
                std::move(failureComplete),
                TaskOutcome::Failed(ExecutionCode::kInternal, message, ExecutionFact::kNotStarted)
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
        if (!inputSize.has_value()) {
            throw std::invalid_argument("执行流缺少输入长度缓存");
        }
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
        m_impl->Queue(m_impl->contract.InputEncoding(), std::move(*source));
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
    enum class StreamAttachment
    {
        kCreate,
        kAccept
    };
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
        explicit Tail(Impl& owner)
            : m_state(owner.state)
            , m_callbacks(owner.Callbacks())
        {
            std::lock_guard<bthread::Mutex> lock(m_state->mutex);
            ++m_state->callbackTails;
        }
        ~Tail()
        {
            m_callbacks.reset();
            std::lock_guard<bthread::Mutex> lock(m_state->mutex);
            --m_state->callbackTails;
            m_state->changed.notify_all();
        }

        const TaskRelayCallbacks* Callbacks() const { return m_callbacks.get(); }
        const std::shared_ptr<const TaskRelayCallbacks>& Snapshot() const { return m_callbacks; }

    private:
        std::shared_ptr<State> m_state;
        std::shared_ptr<const TaskRelayCallbacks> m_callbacks;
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
            Tail tail(*self);
            for (std::size_t index = 0; index < count; ++index) {
                try {
                    auto packet = self->RewriteFailure(side, *packets[index]);
                    const auto confirmed = self->Inspect(side, packet);
                    if (confirmed && side == Side::kDownstream && confirmed->IsSucceeded()) {
                        self->ObserveReturned();
                    }
                    if (confirmed && side == Side::kUpstream) {
                        self->ObserveReceived(*confirmed);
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
            Tail tail(*self);
            if (Clock::now() >= self->contract.Request().deadline) {
                self->Fail("流中转绝对期限已过", ExecutionCode::kTimeout);
            }
        }
        void on_closed(brpc::StreamId) override
        {
            auto self = owner.shared_from_this();
            Tail tail(*self);
            self->Closed(side);
        }
        // handler 借用登记表持有的 Impl，直到两个 on_closed 的真实尾部结束。
        Impl& owner;
        Side side;
        Connection connection = Connection::kUnattached;
        brpc::StreamId stream = brpc::INVALID_STREAM_ID;
    };

    Impl(std::shared_ptr<State> state, StreamContract::Value value, TaskRelayCallbacks callbacks)
        : state(std::move(state))
        , contract(std::move(value))
        , roles(std::make_shared<const TaskRelayCallbacks>(std::move(callbacks)))
        , callbackLifetime(roles)
        , upstream(*this, Side::kUpstream)
        , downstream(*this, Side::kDownstream)
    {
    }
    Endpoint& Select(Side side) { return side == Side::kUpstream ? upstream : downstream; }
    Endpoint& Other(Side side) { return side == Side::kUpstream ? downstream : upstream; }

    bool Attach(Side side, brpc::Controller& controller, StreamAttachment attachment)
    {
        Tail tail(*this);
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
        const auto result = attachment == StreamAttachment::kAccept ? brpc::StreamAccept(&stream, controller, &options)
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
            downstream.connection != Connection::kOpen || !contract.IsBound()) {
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
        Tail tail(*this);
        const auto* callbacks = tail.Callbacks();
        if (!callbacks || !callbacks->classifyFailure) {
            return packet;
        }
        auto readStatus = protocol::v12::TaskReportReadStatus::kInvalid;
        auto failed = protocol::v12::ReadTaskReport(
            frame.outcome(), contract.Request().requestId, contract.Selection(), contract.OutputEncoding(), &readStatus
        );
        if (readStatus != protocol::v12::TaskReportReadStatus::kValid) {
            throw std::invalid_argument("下游失败报告非法，不能改写成可确认终态");
        }
        auto report = ClassifyFailure({std::get<ExecutionFailure>(std::move(failed.value)), std::move(failed.message)});
        protocol::v12::WriteTaskReport(
            contract.Request().requestId, contract.Selection(), contract.OutputEncoding(), {}, report,
            frame.mutable_outcome()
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
        const auto request = contract.Request();
        if (phase != Phase::kForwarding || Clock::now() >= request.deadline) {
            throw std::invalid_argument("中转会话已经关闭或过期");
        }
        const auto inputSize = request.inputSize;
        if (!inputSize.has_value()) {
            throw std::invalid_argument("中转缺少输入长度缓存");
        }
        if (tag == kDataTag) {
            const auto bytes = packet.size() - 1;
            if (side == Side::kUpstream) {
                if (inputPhase != InputPhase::kReceiving || bytes > *inputSize - inputReceived) {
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
        if (!frame.ParseFromArray(bytes.data() + 1, static_cast<int>(bytes.size() - 1))) {
            throw std::invalid_argument("控制帧版本或关联不匹配");
        }
        if (side == Side::kUpstream) {
            if (frame.has_input_finished() && frame.input_finished()) {
                if (inputPhase != InputPhase::kReceiving || inputReceived != *inputSize) {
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
            if (inputPhase != InputPhase::kAccepted || !std::holds_alternative<std::monostate>(result) ||
                frame.result().length() > request.maxResultSize) {
                throw std::invalid_argument("结果头与阶段或实例固定上限不符");
            }
            result = ResultTransfer{static_cast<std::size_t>(frame.result().length())};
        } else if (frame.has_outcome()) {
            // 只解码有限元数据，不拥有正文；成功须等上游完整提交后的确认。
            auto reportStatus = protocol::v12::TaskReportReadStatus::kInvalid;
            auto metadata = protocol::v12::ReadTaskReport(
                frame.outcome(), contract.Request().requestId, contract.Selection(), contract.OutputEncoding(),
                &reportStatus
            );
            if (reportStatus != protocol::v12::TaskReportReadStatus::kValid) {
                throw std::invalid_argument("下游交付报告非法，不能确认完整交付");
            }
            if (const auto* success = std::get_if<TaskDelivered>(&metadata.value)) {
                const auto* transfer = std::get_if<ResultTransfer>(&result);
                if (!transfer || transfer->received != transfer->expected || success->size != transfer->expected ||
                    (!contract.PluginInstanceId().empty() &&
                     success->receipt.pluginInstanceId != contract.PluginInstanceId())) {
                    throw std::invalid_argument("成功回执早于完整正文或插件实例不符");
                }
                result = TaskReport{
                    TaskDelivered{contract.OutputEncoding(), transfer->expected, success->receipt},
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
        while (Clock::now() < contract.Request().deadline) {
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
            const auto deadline = WallDeadline(contract.Request().deadline);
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
    TaskReport ClassifyFailure(TaskReport report)
    {
        Tail tail(*this);
        const auto* callbacks = tail.Callbacks();
        try {
            if (callbacks && callbacks->classifyFailure) {
                auto classified = callbacks->classifyFailure(report);
                if (!classified.IsSucceeded()) {
                    return classified;
                }
                ERRLOG("中转失败政策不能制造成功，保留原失败事实");
            }
        } catch (...) {
            ERRLOG("中转失败政策异常，保留原失败事实");
        }
        return report;
    }
    void ObserveReturned()
    {
        Tail tail(*this);
        const auto* callbacks = tail.Callbacks();
        try {
            if (callbacks && callbacks->returned) {
                callbacks->returned();
            }
        } catch (...) {
            ERRLOG("中转返回观察异常，仍保持原交付流程");
        }
    }
    void ObserveReceived(TaskReport report) noexcept
    {
        Tail tail(*this);
        bool claimed = false;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            if (!resultReceivedNotified) {
                resultReceivedNotified = true;
                claimed = true;
            }
        }
        const auto* callbacks = tail.Callbacks();
        try {
            if (claimed && callbacks && callbacks->resultReceived) {
                callbacks->resultReceived(std::move(report));
            }
        } catch (...) {
            ERRLOG("中转完整接管观察异常，仍收口原始流");
        }
    }
    void Report(TaskReport report)
    {
        Tail tail(*this);
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            if (delivery == Delivery::kReported) {
                return;
            }
            delivery = Delivery::kReported;
        }
        const auto* callbacks = tail.Callbacks();
        if (callbacks) {
            Deliver(callbacks->complete, std::move(report));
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
        Tail tail(*this);
        bool reported;
        brpc::StreamId responseStream = brpc::INVALID_STREAM_ID;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            reported = delivery == Delivery::kReported;
            if (!reported) {
                if (phase == Phase::kForwarding && upstream.connection == Connection::kOpen) {
                    responseStream = upstream.stream;
                }
            }
        }
        if (reported) {
            Close();
            return;
        }
        if (code == ExecutionCode::kTransportFailure && Clock::now() >= contract.Request().deadline) {
            code = ExecutionCode::kTimeout;
        }
        TaskReport failure{ExecutionFailure{code, {}, std::nullopt, ExecutionFact::kMayContinue}, std::move(message)};
        failure = ClassifyFailure(std::move(failure));
        if (responseStream != brpc::INVALID_STREAM_ID) {
            try {
                Frame frame;

                protocol::v12::WriteTaskReport(
                    contract.Request().requestId, contract.Selection(), contract.OutputEncoding(), {},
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
        std::shared_ptr<const TaskRelayCallbacks> released;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            if (upstream.connection != Connection::kClosed || downstream.connection != Connection::kClosed) {
                return;
            }
            released = std::move(roles);
        }
        // 两端关闭后会话不再拥有捕获；实际转发/回调尾部的快照独立保持最后使用期。
        released.reset();
        std::lock_guard<bthread::Mutex> lock(state->mutex);
        state->sessions.erase(registrationId);
        state->changed.notify_all();
    }
    std::shared_ptr<const TaskRelayCallbacks> Callbacks()
    {
        std::lock_guard<bthread::Mutex> lock(mutex);
        return roles ? roles : callbackLifetime.lock();
    }
    bool InstallCallbacks(
        const std::shared_ptr<const TaskRelayCallbacks>& expected, std::shared_ptr<const TaskRelayCallbacks> replacement
    )
    {
        std::shared_ptr<const TaskRelayCallbacks> released;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            if (phase != Phase::kHandshaking || delivery != Delivery::kWaiting || roles != expected) {
                return false;
            }
            released = std::move(roles);
            roles = std::move(replacement);
            callbackLifetime = roles;
        }
        released.reset();
        return true;
    }
    std::shared_ptr<State> state;
    StreamContract contract;
    std::uint64_t registrationId = 0;
    bthread::Mutex mutex;
    Phase phase = Phase::kHandshaking;
    InputPhase inputPhase = InputPhase::kReceiving;
    std::size_t inputReceived = 0;
    std::variant<std::monostate, ResultTransfer, TaskReport> result;
    Delivery delivery = Delivery::kWaiting;
    bool resultReceivedNotified = false;
    std::shared_ptr<const TaskRelayCallbacks> roles;
    std::weak_ptr<const TaskRelayCallbacks> callbackLifetime;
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
    brpc::Controller& upstream, TaskStreamContract contract, TaskRelayCallbacks callbacks
)
{
    return AcceptCall(upstream, std::move(contract), std::move(callbacks));
}
std::shared_ptr<TaskRelay::Session> TaskRelay::AcceptChild(
    brpc::Controller& upstream, TaskStreamChildRequest child, TaskRelayCallbacks callbacks
)
{
    return AcceptCall(upstream, std::move(child), std::move(callbacks));
}
std::shared_ptr<TaskRelay::Session> TaskRelay::AcceptCall(
    brpc::Controller& upstream, StreamContract::Value contractValue, TaskRelayCallbacks callbacks
)
{
    StreamContract contract(contractValue);
    contract.Validate(Clock::now());
    if (!callbacks.complete) {
        throw std::invalid_argument("中转流缺少完成责任");
    }
    const auto request = contract.Request();
    if (Clock::now() >= request.deadline) {
        return {};
    }
    auto impl = std::make_shared<Session::Impl>(m_state, std::move(contractValue), std::move(callbacks));
    Session::Impl::Tail tail(*impl);
    bool admitted = false;
    {
        std::lock_guard<bthread::Mutex> lock(m_state->mutex);
        if (!m_state->closed && m_state->sessions.size() < m_state->options.maxSessions) {
            impl->registrationId = ++m_state->sequence;
            m_state->sessions.emplace(impl->registrationId, impl);
            admitted = true;
        }
    }
    if (!admitted) {
        impl->Close();
        return {};
    }
    if (!impl->Attach(Session::Impl::Side::kUpstream, upstream, Session::Impl::StreamAttachment::kAccept)) {
        return {};
    }
    return std::shared_ptr<Session>(new Session(std::move(impl)));
}
bool TaskRelay::AcceptRejected(brpc::Controller& upstream, std::chrono::steady_clock::time_point deadline)
{
    TaskStreamChildRequest rejected;
    rejected.request.deadline = deadline;
    TaskRelayCallbacks callbacks;
    callbacks.complete = [](TaskReport) {};
    auto impl = std::make_shared<Session::Impl>(m_state, std::move(rejected), std::move(callbacks));
    Session::Impl::Tail tail(*impl);
    {
        std::lock_guard<bthread::Mutex> lock(m_state->mutex);
        if (m_state->closed || m_state->sessions.size() >= m_state->options.maxSessions) {
            return false;
        }
        impl->registrationId = ++m_state->sequence;
        m_state->sessions.emplace(impl->registrationId, impl);
    }
    if (!impl->Attach(Session::Impl::Side::kUpstream, upstream, Session::Impl::StreamAttachment::kAccept)) {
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
    const auto inputSize = m_impl->contract.Request().inputSize;
    if (!inputSize.has_value()) {
        return false;
    }
    WriteInputHeader(downstream, *inputSize);
    return m_impl->Attach(Impl::Side::kDownstream, downstream, Impl::StreamAttachment::kCreate);
}
bool TaskRelay::Session::ObserveResultReceived(TaskReportDone observer)
{
    if (!observer) {
        return false;
    }
    Impl::Tail tail(*m_impl);
    const auto current = m_impl->Callbacks();
    if (!current || current->resultReceived) {
        return false;
    }
    auto callbacks = *current;
    callbacks.resultReceived = std::move(observer);
    return m_impl->InstallCallbacks(current, std::make_shared<const TaskRelayCallbacks>(std::move(callbacks)));
}
bool TaskRelay::Session::SetFailurePolicy(std::function<TaskReport(TaskReport)> policy)
{
    if (!policy) {
        return false;
    }
    Impl::Tail tail(*m_impl);
    const auto current = m_impl->Callbacks();
    if (!current || current->classifyFailure) {
        return false;
    }
    auto callbacks = *current;
    callbacks.classifyFailure = std::move(policy);
    return m_impl->InstallCallbacks(current, std::make_shared<const TaskRelayCallbacks>(std::move(callbacks)));
}
bool TaskRelay::Session::ObserveDelivery(TaskReportDone observer)
{
    if (!observer) {
        return false;
    }
    Impl::Tail tail(*m_impl);
    for (;;) {
        const auto current = m_impl->Callbacks();
        if (!current) {
            return false;
        }
        auto callbacks = *current;
        callbacks.complete = [complete = callbacks.complete, observer](TaskReport report) {
            Deliver(complete, report);
            Deliver(observer, std::move(report));
        };
        if (m_impl->InstallCallbacks(current, std::make_shared<const TaskRelayCallbacks>(std::move(callbacks)))) {
            return true;
        }
        std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
        if (m_impl->phase != Impl::Phase::kHandshaking || m_impl->delivery != Impl::Delivery::kWaiting) {
            return false;
        }
    }
}
bool TaskRelay::Session::BindContract(TaskStreamContract contract)
{
    Impl::Tail tail(*m_impl);
    const auto now = Clock::now();
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    return m_impl->phase == Impl::Phase::kHandshaking && m_impl->contract.Bind(std::move(contract), now);
}
bool TaskRelay::Session::ConfirmHandshake()
{
    Impl::Tail tail(*m_impl);
    return m_impl->ConfirmHandshake();
}
void TaskRelay::Session::RejectHandshake(TaskReport failure)
{
    Impl::Tail tail(*m_impl);
    m_impl->RejectHandshake(std::move(failure));
}
void TaskRelay::Session::Reject(TaskReport failure)
{
    Impl::Tail tail(*m_impl);
    m_impl->Report(std::move(failure));
    m_impl->Close();
}
void TaskRelay::Session::Cancel()
{
    Impl::Tail tail(*m_impl);
    m_impl->Fail("流中转已取消", ExecutionCode::kCancelled);
}

std::function<void()> TaskRelay::Session::Cancellation() const
{
    return [weak = std::weak_ptr<Impl>(m_impl)] {
        if (const auto impl = weak.lock()) {
            Impl::Tail tail(*impl);
            impl->Fail("中转任务已取消", execution_contract::ExecutionCode::kCancelled);
        }
    };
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

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include <brpc/controller.h>
#include <brpc/stream.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <butil/iobuf.h>

#include "ExecutionCodec.h"
#include "TaskStream.h"
#include "TaskStreamInternal.h"
#include "infra/log/Log.h"

namespace dcp {
using namespace task_stream_detail;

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
    // mutex 同时维护以下独立事实，不按某一维度推断其他生命周期：
    // Phase                 允许事件与资源保留
    // Handshaking/Rejected  只处理握手/拒绝尾部，不能开放正文。
    // Forwarding            InputPhase 与 result 分别跟踪双向正文；Delivery 单独维护完成责任。
    // AwaitingReceipt       已有合法终态且实际观察下游关闭，只接收上游 ACK 至首次确认期限。
    // Draining              本地停止事实的有限通信尾部，其 ACK 不产生 resultReceived。
    // Closing               请求关闭两端；Endpoint 的 Closed 才证明实际回调已观察关闭。
    // Delivery 的分类、写出和报告责任与 Phase 独立；回调快照还覆盖最后转发及通知尾部。
    // failureDrainDeadline：新通知尾部从本事件起算；已有确认尾部被停止打断时沿用原期限。
    enum class Phase
    {
        kHandshaking,
        kForwarding,
        kRejected,
        kAwaitingReceipt,
        kDraining,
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
        kClassifyingFailure,  ///< 合法原失败的政策及待写出责任；取消不能再次分类。
        kClassifiedFailure,   ///< 规范化失败已经写出，等待真实 ACK；停止不再追加终态。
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
                    const auto& packet = *packets[index];
                    if (self->DrainFailureNotification(side, packet)) {
                        continue;
                    }
                    auto confirmed = self->Inspect(side, packet);
                    if (confirmed && side == Side::kDownstream && confirmed->IsSucceeded()) {
                        self->ObserveReturned();
                    }
                    if (confirmed && side == Side::kUpstream) {
                        self->ConfirmReceived(std::move(*confirmed), packet);
                        return 0;
                    }
                    if (confirmed && !confirmed->IsSucceeded()) {
                        self->ForwardFailure(std::move(*confirmed));
                        continue;
                    }
                    if (!self->Forward(side, packet)) {
                        self->Fail("流中转已关闭、过期或发送失败");
                        break;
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
            bool draining;
            bool rejected;
            bool awaitingReceipt;
            bool expired;
            {
                std::lock_guard<bthread::Mutex> lock(self->mutex);
                draining = self->phase == Phase::kDraining;
                rejected = self->phase == Phase::kRejected;
                awaitingReceipt = self->phase == Phase::kAwaitingReceipt;
                expired = (draining || awaitingReceipt) && Clock::now() >= self->failureDrainDeadline;
            }
            if (draining) {
                if (expired) {
                    self->Close();
                }
            } else if (awaitingReceipt) {
                if (expired) {
                    self->Fail("合法结果的接管确认尾部已到期", ExecutionCode::kTimeout);
                }
            } else if (Clock::now() >= self->contract.Request().deadline) {
                if (rejected) {
                    self->Close();
                } else {
                    self->Fail("流中转绝对期限已过", ExecutionCode::kTimeout);
                }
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

    /** @brief 调用方持有 mutex；未挂载的下游直接记为关闭，已打开的下游交由锁外 StreamClose。 */
    brpc::StreamId TakeDownstreamToCloseLocked()
    {
        if (downstream.connection == Connection::kUnattached) {
            downstream.connection = Connection::kClosed;
            return brpc::INVALID_STREAM_ID;
        }
        return downstream.connection == Connection::kOpen ? downstream.stream : brpc::INVALID_STREAM_ID;
    }

    /** @brief 调用方持有 mutex；非阻塞写入与状态提交同锁，防止分类返回后的 Close 抢先关闭上游。 */
    bool TryWriteStopNoticeLocked(ExecutionCode code, const std::string& message) noexcept
    {
        try {
            Frame frame;
            protocol::WriteTaskReport(
                contract.Request().requestId,
                {ExecutionFailure{code, {}, std::nullopt, ExecutionFact::kMayContinue}, message},
                frame.mutable_outcome()
            );
            const auto packet = ControlPacket(frame);
            return brpc::StreamWrite(upstream.stream, packet) == 0;
        } catch (...) {
            ERRLOG("分类期间停止事实发送异常，仍关闭并保留原完成责任");
            return false;
        }
    }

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
    /** @brief 停止通知只由上游 ACK 或首次绝对期限收尾；迟到输入和下游事件不能抢关。 */
    bool DrainFailureNotification(Side side, const butil::IOBuf& packet)
    {
        bool close;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            if (phase != Phase::kDraining) {
                return false;
            }
            close = Clock::now() >= failureDrainDeadline;
            if (!close && side == Side::kUpstream) {
                close = IsResultAcknowledgement(packet);
            }
        }
        if (close) {
            // 这只是停止事实的通信确认，不观察 resultReceived，也不再次交付业务结果。
            Close();
        }
        return true;
    }
    void InspectDataFrameLocked(Side side, std::size_t bytes, std::size_t inputSize)
    {
        if (side == Side::kUpstream) {
            if (inputPhase != InputPhase::kReceiving || bytes > inputSize - inputReceived) {
                throw std::invalid_argument("输入块超出已声明阶段或长度");
            }
            inputReceived += bytes;
            return;
        }
        auto* transfer = std::get_if<ResultTransfer>(&result);
        if (!transfer || bytes > transfer->expected - transfer->received) {
            throw std::invalid_argument("结果块超出已声明阶段或长度");
        }
        transfer->received += bytes;
    }
    std::optional<TaskReport> InspectUpstreamControlLocked(
        const Frame& frame, bool awaitingReceipt, std::size_t inputSize
    )
    {
        if (awaitingReceipt && (!frame.has_result_received() || !frame.result_received())) {
            throw std::invalid_argument("结果确认尾部不再接受输入事件");
        }
        if (frame.has_input_finished() && frame.input_finished()) {
            if (inputPhase != InputPhase::kReceiving || inputReceived != inputSize) {
                throw std::invalid_argument("输入尚未完整传递");
            }
            inputPhase = InputPhase::kSent;
            return std::nullopt;
        }
        if (frame.has_result_received() && frame.result_received()) {
            const auto* ready = std::get_if<TaskReport>(&result);
            if (!ready || (delivery != Delivery::kWaiting && delivery != Delivery::kClassifiedFailure)) {
                throw std::invalid_argument("尚无完整结果可确认");
            }
            auto report = *ready;
            // ACK 校验与完成权属于同一事务，锁外观察前不能再让取消抢占原报告。
            delivery = Delivery::kReported;
            return report;
        }
        throw std::invalid_argument("上游控制事件不合法");
    }
    std::optional<TaskReport> InspectDownstreamControlLocked(const Frame& frame, const TaskStreamRequest& request)
    {
        if (frame.has_input_accepted() && frame.input_accepted()) {
            if (inputPhase != InputPhase::kSent) {
                throw std::invalid_argument("输入接纳确认与阶段不符");
            }
            inputPhase = InputPhase::kAccepted;
            return std::nullopt;
        }
        if (frame.has_result()) {
            if (inputPhase != InputPhase::kAccepted || !std::holds_alternative<std::monostate>(result) ||
                frame.result().length() > request.maxResultSize) {
                throw std::invalid_argument("结果头与阶段或实例固定上限不符");
            }
            result = ResultTransfer{static_cast<std::size_t>(frame.result().length())};
            return std::nullopt;
        }
        if (!frame.has_outcome()) {
            throw std::invalid_argument("下游控制事件不合法");
        }
        // 只解码有限元数据，不拥有正文；成功须等上游完整提交后的确认。
        auto decoded = protocol::ReadTaskReport(
            frame.outcome(), request.requestId, contract.Selection(), contract.OutputEncoding()
        );
        if (std::holds_alternative<std::string>(decoded)) {
            throw std::invalid_argument("下游交付报告非法，不能确认完整交付");
        }
        auto metadata = std::get<TaskReport>(std::move(decoded));
        if (const auto* success = std::get_if<TaskDelivered>(&metadata.value)) {
            const auto* transfer = std::get_if<ResultTransfer>(&result);
            if (!transfer || transfer->received != transfer->expected || success->size != transfer->expected ||
                (!contract.PluginInstanceId().empty() &&
                 success->receipt.pluginInstanceId != contract.PluginInstanceId())) {
                throw std::invalid_argument("成功回执早于完整正文或插件实例不符");
            }
            // Codec 已核对编码，上面已核对真实长度与实例；直接接管同一份完整报告。
            result = std::move(metadata);
            return std::get<TaskReport>(result);
        }
        if (std::holds_alternative<TaskReport>(result) || delivery != Delivery::kWaiting) {
            throw std::invalid_argument("结果元数据重复");
        }
        result = std::move(metadata);
        auto report = std::get<TaskReport>(result);
        // 先接纳合法原失败并领取其政策责任；分类期间取消只能关闭通信，不能再运行另一政策。
        delivery = Delivery::kClassifyingFailure;
        return report;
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
        const bool awaitingReceipt = phase == Phase::kAwaitingReceipt;
        const bool acceptsEvents = phase == Phase::kForwarding || awaitingReceipt;
        const auto receiveDeadline = awaitingReceipt ? failureDrainDeadline : request.deadline;
        if (!acceptsEvents || Clock::now() >= receiveDeadline) {
            throw std::invalid_argument("中转会话已经关闭或过期");
        }
        if (awaitingReceipt && side != Side::kUpstream) {
            throw std::invalid_argument("结果确认尾部只接收上游 ACK");
        }
        const auto inputSize = request.inputSize;
        if (!inputSize.has_value()) {
            throw std::invalid_argument("中转缺少输入长度缓存");
        }
        if (tag == kDataTag) {
            InspectDataFrameLocked(side, packet.size() - 1, *inputSize);
            return std::nullopt;
        }
        if (tag != kControlTag || packet.size() > kMaxControlBytes + 1) {
            throw std::invalid_argument("控制帧标记或长度无效");
        }
        Frame frame;
        if (!ReadControlFrame(packet, frame)) {
            throw std::invalid_argument("控制帧版本或关联不匹配");
        }
        if (side == Side::kUpstream) {
            return InspectUpstreamControlLocked(frame, awaitingReceipt, *inputSize);
        }
        return InspectDownstreamControlLocked(frame, request);
    }
    /** @brief 失败报告仅在写入被接纳的同一锁内提交已分类状态，避免停止越过尚未写出的原报告。 */
    bool Forward(Side from, const butil::IOBuf& packet, TaskReport* classifiedFailure = nullptr)
    {
        {
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            ++state->forwarding;
        }
        // 一次回调只保留当前块；StreamWrite 接管其 IOBuf 借用，EAGAIN 直接向来源传播背压。
        bool sent = false;
        try {
            while (true) {
                brpc::StreamId target;
                int code;
                auto writeDeadline = contract.Request().deadline;
                {
                    std::lock_guard<bthread::Mutex> lock(mutex);
                    const bool completingFailure = classifiedFailure && phase == Phase::kAwaitingReceipt;
                    if (completingFailure) {
                        writeDeadline = std::min(writeDeadline, failureDrainDeadline);
                    }
                    if ((phase != Phase::kForwarding && !completingFailure) || Clock::now() >= writeDeadline ||
                        Other(from).connection != Connection::kOpen ||
                        (classifiedFailure && delivery != Delivery::kClassifyingFailure)) {
                        break;
                    }
                    target = Other(from).stream;
                    // StreamWrite 不阻塞、不调用用户回调。写入与状态提交同锁；EAGAIN 在锁外等容量。
                    code = brpc::StreamWrite(target, packet);
                    if (code == 0 && classifiedFailure) {
                        result = std::move(*classifiedFailure);
                        delivery = Delivery::kClassifiedFailure;
                    }
                }
                if (code == 0) {
                    sent = true;
                    break;
                }
                if (code != EAGAIN) {
                    break;
                }
                const auto deadline = WallDeadline(writeDeadline);
                if (brpc::StreamWait(target, &deadline) != 0) {
                    break;
                }
            }
        } catch (...) {
            ERRLOG("流中转发送异常，仍归还真实转发容量");
        }
        {
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            --state->forwarding;
            state->changed.notify_all();
        }
        return sent;
    }
    TaskReport ClassifyFailure(TaskReport report, const TaskRelayCallbacks* callbacks)
    {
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
    /** @brief 只处理 Inspect 已接纳并保留政策权的原失败；任何异常都由同一责任收口。 */
    void ForwardFailure(TaskReport original)
    {
        Tail tail(*this);
        const auto* callbacks = tail.Callbacks();
        try {
            auto report = ClassifyFailure(original, callbacks);
            Frame frame;
            try {
                protocol::WriteTaskReport(contract.Request().requestId, report, frame.mutable_outcome());
            } catch (...) {
                // 非法政策结果不能替换已经校验的原失败，也不能再运行一次退役政策。
                ERRLOG("中转失败政策返回非法元数据，保留原报告");
                report = original;
                frame.Clear();
                protocol::WriteTaskReport(contract.Request().requestId, report, frame.mutable_outcome());
            }
            const auto packet = ControlPacket(frame);
            if (Forward(Side::kDownstream, packet, &report)) {
                return;
            }
            Fail("已分类的下游失败无法继续交付");
            bool keepNotificationTail = false;
            {
                std::lock_guard<bthread::Mutex> lock(mutex);
                if (delivery != Delivery::kClassifyingFailure) {
                    return;
                }
                // 取消或发送失败不能再次分类；原责任交付规范化失败，已经发送的停止事实另行排空。
                delivery = Delivery::kReported;
                keepNotificationTail = phase == Phase::kDraining;
            }
            if (callbacks) {
                Deliver(callbacks->complete, std::move(report));
            }
            if (!keepNotificationTail) {
                Close();
            }
        } catch (...) {
            ERRLOG("中转失败报告处理异常，仍由原责任交付失败并排空");
            std::optional<TaskReport> completion;
            bool keepNotificationTail;
            {
                std::lock_guard<bthread::Mutex> lock(mutex);
                if (delivery == Delivery::kClassifyingFailure) {
                    completion.emplace(std::move(original));
                } else if (delivery == Delivery::kClassifiedFailure) {
                    completion.emplace(std::move(std::get<TaskReport>(result)));
                }
                if (completion) {
                    delivery = Delivery::kReported;
                }
                keepNotificationTail = phase == Phase::kDraining;
            }
            if (completion && callbacks) {
                Deliver(callbacks->complete, std::move(*completion));
            }
            if (!keepNotificationTail) {
                Close();
            }
        }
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
    void ObserveReceived(const TaskReport& report) noexcept
    {
        Tail tail(*this);
        bool claimed = false;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            claimed = !std::exchange(resultReceivedNotified, true);
        }
        const auto* callbacks = tail.Callbacks();
        try {
            if (claimed && callbacks && callbacks->resultReceived) {
                callbacks->resultReceived(report);
            }
        } catch (...) {
            ERRLOG("中转完整接管观察异常，仍收口原始流");
        }
    }
    /** @brief 上游完整接管已经成立；先提交完成权，再观察和尽力转发 ACK。 */
    void ConfirmReceived(TaskReport report, const butil::IOBuf& acknowledgement)
    {
        Tail tail(*this);
        // Inspect 已在校验 ACK 的同一锁内领取完成权。
        ObserveReceived(report);
        // 下游已经退出时由结果确认查询恢复；ACK 转发失败不能推翻上游的真实接管。
        Forward(Side::kUpstream, acknowledgement);
        if (const auto* callbacks = tail.Callbacks()) {
            Deliver(callbacks->complete, std::move(report));
        }
        Close();
    }
    std::optional<TaskReport> RejectHandshake(TaskReport failure)
    {
        Tail tail(*this);
        brpc::StreamId closing = brpc::INVALID_STREAM_ID;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            if (phase == Phase::kClosing || phase == Phase::kDraining || delivery != Delivery::kWaiting) {
                return std::nullopt;
            }
            phase = Phase::kRejected;
            delivery = Delivery::kReported;
            closing = TakeDownstreamToCloseLocked();
        }
        if (failure.IsSucceeded()) {
            failure = {ExecutionFailure{ExecutionCode::kInternal, {}, std::nullopt, ExecutionFact::kNotStarted}, {}};
        }
        const auto* callbacks = tail.Callbacks();
        std::optional<TaskReport> response;
        try {
            // 参数复制也在边界内，政策失败时仍保有原报告及已领取的通知责任。
            failure = ClassifyFailure(failure, callbacks);
            response.emplace(failure);
        } catch (...) {
            // 回复副本分配失败也不能丢失已经领取的完成权或跳过真实关闭；适配器保留原失败回复。
            ERRLOG("中转握手拒绝报告复制失败，仍交付已领取的失败并关闭下游");
        }
        if (callbacks) {
            Deliver(callbacks->complete, std::move(failure));
        }
        if (closing != brpc::INVALID_STREAM_ID) {
            brpc::StreamClose(closing);
        }
        Retire();
        return response;
    }
    /** @brief 已建立流只保留有限的停止事实发送尾部，绝不等待原业务期限。 */
    void Abort(std::string message, ExecutionCode code)
    {
        bool forwarding;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            if (phase == Phase::kAwaitingReceipt || phase == Phase::kDraining) {
                return;
            }
            forwarding = phase == Phase::kForwarding;
        }
        // 与自然失败共用完成权、分类和至多50ms的通知尾部。先告知上游停止事实，
        // 否则本端主动停止会被上游误报成插件/节点失联。下游仍立即关闭。
        Fail(std::move(message), code);
        if (!forwarding) {
            // 未完成握手或已有拒绝的流没有结果交付责任，主动停止直接关两端。
            Close();
        }
    }
    struct FailPlan
    {
        enum class Action
        {
            kNone,
            kCloseOnly,
            kClassifyingStopped,
            kDeliverClassified,
            kDeliverNewFailure,
        };
        Action action = Action::kNone;
        ExecutionCode code = ExecutionCode::kTransportFailure;
        brpc::StreamId responseStream = brpc::INVALID_STREAM_ID;
        brpc::StreamId downstreamStream = brpc::INVALID_STREAM_ID;
        bool keepNotificationTail = false;
        std::optional<TaskReport> classified;
    };
    FailPlan PlanFailLocked(ExecutionCode code, const std::string& message)
    {
        FailPlan plan;
        if (phase == Phase::kRejected || phase == Phase::kDraining) {
            return plan;
        }
        const auto now = Clock::now();
        const bool awaitingReceipt = phase == Phase::kAwaitingReceipt;
        const bool receiptExpired = awaitingReceipt && now >= failureDrainDeadline;
        if (receiptExpired || (code == ExecutionCode::kTransportFailure && now >= contract.Request().deadline)) {
            // Inspect/发送者也可能先于 idle 发现到期；不把确认期限耗尽归为远端失联。
            code = ExecutionCode::kTimeout;
        }
        plan.code = code;
        if (delivery == Delivery::kClassifyingFailure) {
            // 原失败的分类者保留通知责任；停止事实沿独立、有限的通信尾部发送，
            // 不再次分类，也不把其 ACK 伪装为原失败已经接管。
            plan.action = FailPlan::Action::kClassifyingStopped;
            if ((phase == Phase::kForwarding || awaitingReceipt) && upstream.connection == Connection::kOpen) {
                const bool stoppingSent = TryWriteStopNoticeLocked(code, message);
                if (stoppingSent && !receiptExpired) {
                    phase = Phase::kDraining;
                    if (!awaitingReceipt) {
                        failureDrainDeadline = now + kFailureDrainGrace;
                    }
                    plan.keepNotificationTail = true;
                } else {
                    phase = Phase::kClosing;
                }
                plan.downstreamStream = TakeDownstreamToCloseLocked();
            } else {
                phase = Phase::kClosing;
            }
            return plan;
        }
        if (delivery == Delivery::kClassifiedFailure) {
            plan.action = FailPlan::Action::kDeliverClassified;
            plan.classified.emplace(std::move(std::get<TaskReport>(result)));
            delivery = Delivery::kReported;
            phase = Phase::kClosing;
            return plan;
        }
        if (delivery != Delivery::kWaiting) {
            plan.action = FailPlan::Action::kCloseOnly;
            return plan;
        }
        plan.action = FailPlan::Action::kDeliverNewFailure;
        delivery = Delivery::kReported;
        // 已转发的合法终态不能用另一份失败覆盖；缺少 ACK 只报告交付仍不确定。
        if (phase == Phase::kForwarding && upstream.connection == Connection::kOpen &&
            !std::holds_alternative<TaskReport>(result)) {
            plan.responseStream = upstream.stream;
            phase = Phase::kDraining;
            failureDrainDeadline = Clock::now() + kFailureDrainGrace;
            plan.downstreamStream = TakeDownstreamToCloseLocked();
        } else {
            phase = Phase::kClosing;
        }
        return plan;
    }
    void Fail(std::string message, ExecutionCode code = ExecutionCode::kTransportFailure)
    {
        Tail tail(*this);
        FailPlan plan;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            plan = PlanFailLocked(code, message);
        }
        switch (plan.action) {
            case FailPlan::Action::kNone:
                return;
            case FailPlan::Action::kCloseOnly:
                Close();
                return;
            case FailPlan::Action::kClassifyingStopped:
                if (!plan.keepNotificationTail) {
                    Close();
                } else if (plan.downstreamStream != brpc::INVALID_STREAM_ID) {
                    brpc::StreamClose(plan.downstreamStream);
                }
                return;
            case FailPlan::Action::kDeliverClassified:
                if (const auto* callbacks = tail.Callbacks()) {
                    Deliver(callbacks->complete, std::move(*plan.classified));
                }
                Close();
                return;
            case FailPlan::Action::kDeliverNewFailure:
                break;
        }
        const auto* callbacks = tail.Callbacks();
        TaskReport failure{
            ExecutionFailure{plan.code, {}, std::nullopt, ExecutionFact::kMayContinue}, std::move(message)
        };
        failure = ClassifyFailure(std::move(failure), callbacks);
        bool sent = false;
        if (plan.responseStream != brpc::INVALID_STREAM_ID) {
            try {
                Frame frame;
                protocol::WriteTaskReport(contract.Request().requestId, failure, frame.mutable_outcome());
                const auto packet = ControlPacket(frame);
                sent = brpc::StreamWrite(plan.responseStream, packet) == 0;
            } catch (...) {
                ERRLOG("中转失败事实回传异常，仍关闭并排空");
            }
        }
        if (callbacks) {
            Deliver(callbacks->complete, std::move(failure));
        }
        if (!sent) {
            Close();
        } else if (plan.downstreamStream != brpc::INVALID_STREAM_ID) {
            // 合成失败只有有限通知尾部；握手拒绝保留 RPC 错误的职责由 RejectHandshake 独立维护。
            brpc::StreamClose(plan.downstreamStream);
        }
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
        bool preserveUpstream;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            Select(side).connection = Connection::kClosed;
            const bool downstreamClosed = side == Side::kDownstream;
            const bool hasTerminalReport = std::holds_alternative<TaskReport>(result);
            const bool awaitsDelivery = delivery == Delivery::kWaiting || delivery == Delivery::kClassifyingFailure ||
                                        delivery == Delivery::kClassifiedFailure;
            if (downstreamClosed && phase == Phase::kForwarding && awaitsDelivery && hasTerminalReport) {
                // 已有合法终态，关闭不能重新判定插件失联。给在途上游 ACK 一个有限入口，
                // 收到它即记录原结果；无 ACK 到期只报告确认超时，不伪造接管或摘除健康实例。
                phase = Phase::kAwaitingReceipt;
                failureDrainDeadline = Clock::now() + kFailureDrainGrace;
            }
            preserveUpstream = downstreamClosed && (phase == Phase::kHandshaking || phase == Phase::kRejected ||
                                                    phase == Phase::kDraining || phase == Phase::kAwaitingReceipt);
        }
        if (preserveUpstream) {
            Retire();
            return;
        }
        Fail(
            "流中转关闭前未确认完整交付",
            side == Side::kUpstream ? ExecutionCode::kCancelled : ExecutionCode::kTransportFailure
        );
        Retire();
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
    Clock::time_point failureDrainDeadline;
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
        session->Abort("流中转正在关闭", ExecutionCode::kStopping);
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
bool TaskRelay::Session::BindHandshakeContract(TaskStreamContract contract)
{
    Impl::Tail tail(*m_impl);
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    return m_impl->phase == Impl::Phase::kHandshaking &&
           m_impl->contract.BindHandshake(std::move(contract), Clock::now());
}
bool TaskRelay::Session::ConfirmHandshake()
{
    Impl::Tail tail(*m_impl);
    return m_impl->ConfirmHandshake();
}
std::optional<TaskReport> TaskRelay::Session::RejectHandshake(TaskReport failure)
{
    Impl::Tail tail(*m_impl);
    return m_impl->RejectHandshake(std::move(failure));
}
void TaskRelay::Session::Cancel()
{
    Impl::Tail tail(*m_impl);
    m_impl->Abort("流中转已取消", ExecutionCode::kCancelled);
}

std::function<void()> TaskRelay::Session::Cancellation() const
{
    return [weak = std::weak_ptr<Impl>(m_impl)] {
        if (const auto impl = weak.lock()) {
            Impl::Tail tail(*impl);
            impl->Abort("中转任务已取消", execution_contract::ExecutionCode::kCancelled);
        }
    };
}
}  // namespace dcp

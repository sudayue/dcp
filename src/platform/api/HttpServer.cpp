#include "HttpServer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <climits>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <brpc/callback.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/details/controller_private_accessor.h>
#include <brpc/progressive_attachment.h>
#include <brpc/progressive_reader.h>
#include <brpc/server.h>
#include <brpc/socket.h>
#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <butil/strings/string_util.h>
#include <nlohmann/json.hpp>
#include <sys/socket.h>

#include "HttpError.h"
#include "HttpRoute.h"
#include "http_gateway.pb.h"
#include "infra/log/Log.h"

namespace dcp {
namespace {
using Clock = std::chrono::steady_clock;
constexpr std::size_t kMaxDiscoveryConcurrency = 4;

enum class EntryGroup : std::size_t
{
    kCalculation,
    kDiscovery,
    kMetrics,
    kProbe,
    kReject
};

std::string_view Trim(std::string_view value)
{
    const auto first = value.find_first_not_of(" \t");
    if (first == std::string_view::npos) {
        return value.substr(0, 0);
    }
    const auto last = value.find_last_not_of(" \t");
    return value.substr(first, last - first + 1);
}

std::string Normalize(std::string_view value)
{
    std::string output(Trim(value));
    ::StringToLowerASCII(&output);
    return output;
}

GatewayHttpResponse ErrorResponse(int status, const std::string& message)
{
    return MakeHttpErrorResponse(status, HttpStatusErrorCode(status), message);
}

void WriteResponse(brpc::Controller& controller, GatewayHttpResponse response)
{
    auto& header = controller.http_response();
    header.set_status_code(response.status);
    header.set_content_type(response.contentType);
    for (const auto& [name, value] : response.headers) {
        header.SetHeader(name, value);
    }
    if (const auto* body = std::get_if<std::string>(&response.body)) {
        controller.response_attachment().append(*body);
    }
}

void Reject(brpc::Controller& controller, int status, const std::string& message)
{
    WARNLOG(
        "HTTP 入口拒绝：method=%s path=%s http_status=%d 原因=%s",
        brpc::HttpMethod2Str(controller.http_request().method()), controller.http_request().uri().path().c_str(),
        status, message.c_str()
    );
    // 头阶段拒绝可能留下未消费正文，关闭连接以保持后续请求边界。
    controller.http_response().SetHeader("Connection", "close");
    WriteResponse(controller, ErrorResponse(status, message));
}

EntryGroup GroupOf(HttpAction action)
{
    switch (action) {
        case HttpAction::kListPlugins:
        case HttpAction::kDescribePlugin:
            return EntryGroup::kDiscovery;
        case HttpAction::kInvokePlugin:
            return EntryGroup::kCalculation;
        case HttpAction::kMetrics:
            return EntryGroup::kMetrics;
        case HttpAction::kProbe:
            return EntryGroup::kProbe;
    }
    return EntryGroup::kReject;
}

}  // namespace

void ValidateHttpServerOptions(const HttpServerOptions& options)
{
    const auto positiveDuration = [](std::chrono::milliseconds value) {
        return value.count() > 0 && value.count() <= INT_MAX;
    };
    if (options.listenAddress.empty()) {
        throw std::invalid_argument("http.listenAddress 不能为空");
    }
    if (options.maxConcurrency == 0 || options.maxConcurrency > INT_MAX) {
        throw std::invalid_argument("http.maxConcurrency 必须在 1 至 INT_MAX 之间");
    }
    if (options.payloadMaxLength == 0 || options.payloadMaxLength > kMaxHttpInputBytes) {
        throw std::invalid_argument("http.payloadMaxLength 必须在 1 字节至 4 MiB 之间");
    }
    if (options.maxBufferedPayloadSize < options.payloadMaxLength || options.maxBufferedPayloadSize > INT_MAX) {
        throw std::invalid_argument(
            "http.maxBufferedPayloadSize 必须不小于 http.payloadMaxLength，且不超过 INT_MAX 字节"
        );
    }
    if (!positiveDuration(options.idleTimeout) || options.idleTimeout.count() % 1000 != 0) {
        throw std::invalid_argument("http.idleTimeout 必须为 1 至 INT_MAX 毫秒，且为整数秒");
    }
    if (!positiveDuration(options.receiveTimeout)) {
        throw std::invalid_argument("http.receiveTimeout 必须为 1 至 INT_MAX 毫秒");
    }
}

struct HttpServer::Impl
{
    class ApiService final : public platform::http::api
    {
    public:
        explicit ApiService(Impl& owner)
            : m_owner(owner)
        {
        }
        void default_method(
            google::protobuf::RpcController* controller, const platform::http::HttpRequest*,
            platform::http::HttpResponse*, google::protobuf::Closure* done
        ) override
        {
            m_owner.Dispatch(static_cast<brpc::Controller*>(controller), done);
        }

    private:
        Impl& m_owner;
    };

    /** @brief 读取器可能晚于 Controller 结束；共享准入状态独立保活，不借用 Impl。 */
    struct Ingress
    {
        explicit Ingress(const HttpServerOptions& options)
            : maxConcurrency(options.maxConcurrency)
            , maxBufferedPayloadSize(options.maxBufferedPayloadSize)
        {
        }
        const std::size_t maxConcurrency;
        const std::size_t maxBufferedPayloadSize;
        std::mutex mutex;
        std::condition_variable drained;
        std::array<std::size_t, static_cast<std::size_t>(EntryGroup::kProbe)> counts{};
        std::size_t reservedBytes = 0;
        std::size_t readers = 0;
        bool stopping = false;
    };

    /** @brief 一次头阶段接纳及接收/适配尾部的许可，所有字节预留由同一准入锁维护。 */
    class Admission
    {
    public:
        Admission(std::shared_ptr<Ingress> ingress, EntryGroup group, std::size_t bytes)
            : m_ingress(std::move(ingress))
            , m_group(group)
        {
            std::lock_guard<std::mutex> lock(m_ingress->mutex);
            const bool businessGroup = m_group != EntryGroup::kProbe;
            const auto index = static_cast<std::size_t>(m_group);
            const auto groupLimit = m_group == EntryGroup::kDiscovery
                                        ? std::min(m_ingress->maxConcurrency, kMaxDiscoveryConcurrency)
                                        : m_ingress->maxConcurrency;
            m_granted = !m_ingress->stopping && (!businessGroup || m_ingress->counts[index] < groupLimit) &&
                        bytes <= m_ingress->maxBufferedPayloadSize - m_ingress->reservedBytes;
            if (m_granted) {
                if (businessGroup) {
                    ++m_ingress->counts[index];
                }
                m_bytes = bytes;
                m_ingress->reservedBytes += bytes;
            }
        }
        ~Admission()
        {
            if (m_granted) {
                std::lock_guard<std::mutex> lock(m_ingress->mutex);
                if (m_group != EntryGroup::kProbe) {
                    --m_ingress->counts[static_cast<std::size_t>(m_group)];
                }
                m_ingress->reservedBytes -= m_bytes;
                m_ingress->drained.notify_all();
            }
        }
        Admission(const Admission&) = delete;
        Admission& operator=(const Admission&) = delete;
        bool Granted() const { return m_granted; }
        void ReleaseBody()
        {
            std::lock_guard<std::mutex> lock(m_ingress->mutex);
            m_ingress->reservedBytes -= std::exchange(m_bytes, 0);
            m_ingress->drained.notify_all();
        }
        bool Reserve(std::size_t bytes)
        {
            std::lock_guard<std::mutex> lock(m_ingress->mutex);
            if (m_ingress->stopping || bytes > m_ingress->maxBufferedPayloadSize - m_ingress->reservedBytes) {
                return false;
            }
            m_bytes += bytes;
            m_ingress->reservedBytes += bytes;
            return true;
        }

    private:
        std::shared_ptr<Ingress> m_ingress;
        EntryGroup m_group;
        std::size_t m_bytes = 0;
        bool m_granted = false;
    };

    struct ReceiveLimits
    {
        std::size_t maxLength;
        std::optional<std::size_t> expectedLength;
        Clock::time_point deadline;
    };

    class ReceiveState
    {
    public:
        enum class Outcome
        {
            kReceiving,
            kComplete,
            kFailed,
            kTimedOut,
            kStopped
        };
        ReceiveState(std::shared_ptr<Admission> admission, ReceiveLimits limits)
            : m_admission(std::move(admission))
            , m_limits(limits)
        {
        }
        bool Initialize()
        {
            std::unique_lock<bthread::Mutex> lock(m_mutex);
            const auto initialCapacity = m_limits.expectedLength.value_or(0);
            m_body.reserve(initialCapacity);
            return m_outcome == Outcome::kReceiving;
        }

        butil::Status Append(const void* data, std::size_t length) noexcept
        {
            std::unique_lock<bthread::Mutex> lock(m_mutex);
            if (m_outcome != Outcome::kReceiving) {
                return butil::Status(ECANCELED, "HTTP 接收已结束");
            }
            if (Clock::now() >= m_limits.deadline) {
                Finish(Outcome::kTimedOut);
                return butil::Status(ETIMEDOUT, "HTTP 接收超过绝对期限");
            }
            if (length > m_limits.maxLength - m_body.size()) {
                Finish(Outcome::kFailed);
                return butil::Status(EFBIG, "HTTP 实际正文超过单请求容量");
            }
            if (!m_limits.expectedLength && !m_admission->Reserve(length)) {
                Finish(Outcome::kFailed);
                return butil::Status(ENOBUFS, "HTTP 共享正文容量不足");
            }
            try {
                const auto requiredSize = m_body.size() + length;
                if (requiredSize > m_body.capacity()) {
                    const auto growthTarget = std::max(requiredSize, m_body.capacity() * 2);
                    const auto boundedCapacity = std::min(growthTarget, m_limits.maxLength);
                    m_body.reserve(boundedCapacity);
                }
                m_body.append(static_cast<const char*>(data), length);
            } catch (...) {
                Finish(Outcome::kFailed);
                return butil::Status(ENOMEM, "HTTP 正文缓冲分配失败");
            }
            return {};
        }
        void End(const butil::Status& status)
        {
            std::unique_lock<bthread::Mutex> lock(m_mutex);
            if (m_outcome != Outcome::kReceiving) {
                return;
            }
            if (Clock::now() >= m_limits.deadline) {
                Finish(Outcome::kTimedOut);
                return;
            }
            // brpc 只在 Content-Length 或 chunked 分帧完整时报告成功；截断和解析错误沿 status 交付。
            if (!status.ok()) {
                Finish(Outcome::kFailed);
                return;
            }
            Finish(Outcome::kComplete);
        }
        void Stop()
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            m_stopRequested = true;
            if (m_outcome == Outcome::kReceiving) {
                Finish(Outcome::kStopped);
            }
        }
        void Cancel()
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            m_stopRequested = true;
            if (m_outcome == Outcome::kReceiving) {
                Finish(Outcome::kFailed);
            }
        }
        bool StopRequested()
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            return m_stopRequested;
        }
        bool Wait(std::string& output)
        {
            std::unique_lock<bthread::Mutex> lock(m_mutex);
            while (m_outcome == Outcome::kReceiving) {
                const auto remaining =
                    std::chrono::duration_cast<std::chrono::microseconds>(m_limits.deadline - Clock::now());
                if (remaining.count() <= 0) {
                    Finish(Outcome::kTimedOut);
                    break;
                }
                // bthread 等待使用微秒；短周期复核单调截止点，不受持续低速上传延长。
                m_changed.wait_for(lock, static_cast<long>(std::min<std::int64_t>(remaining.count(), 100000)));
            }
            if (m_outcome != Outcome::kComplete) {
                return false;
            }
            output = std::move(m_body);
            return true;
        }

    private:
        void Finish(Outcome outcome)
        {
            m_outcome = outcome;
            m_changed.notify_all();
        }
        // 正文先析构，随后许可归还；读取器可能持有最后一个接收状态引用。
        std::shared_ptr<Admission> m_admission;
        ReceiveLimits m_limits;
        std::string m_body;
        bthread::Mutex m_mutex;
        bthread::ConditionVariable m_changed;
        Outcome m_outcome = Outcome::kReceiving;
        bool m_stopRequested = false;
    };

    class Reader final : public brpc::ProgressiveReader
    {
    public:
        Reader(std::shared_ptr<ReceiveState> state, std::shared_ptr<Ingress> ingress)
            : m_state(std::move(state))
            , m_ingress(std::move(ingress))
        {
            std::lock_guard<std::mutex> lock(m_ingress->mutex);
            ++m_ingress->readers;
        }
        butil::Status OnReadOnePart(const void* data, std::size_t length) override
        {
            return m_state->Append(data, length);
        }
        void OnEndOfMessage(const butil::Status& status) override
        {
            auto ingress = m_ingress;
            m_state->End(status);
            delete this;
            std::lock_guard<std::mutex> lock(ingress->mutex);
            --ingress->readers;
            ingress->drained.notify_all();
        }

    private:
        std::shared_ptr<ReceiveState> m_state;
        std::shared_ptr<Ingress> m_ingress;
    };

    // 每个响应只有两个可复用块；块的最后 IOBuf 引用决定归还，不能按 Write 返回值复用。
    static constexpr std::size_t kSendBlockBytes = 1024 * 1024;
    static constexpr std::size_t kSendWorkers = 4;
    struct SendBlock
    {
        std::vector<char> bytes;
        std::size_t size = 0;
        std::uint64_t generation = 0;
        bool held = false;
    };
    /** @brief 不拥有 PA；原正文、文件和许可晚于全部块引用释放，避免拥有环。 */
    struct ResponseBody
    {
        std::shared_ptr<Admission> admission;
        JobResult result;
        std::array<SendBlock, 2> blocks;
    };
    struct SendState
    {
        std::shared_ptr<ResponseBody> body;
        butil::intrusive_ptr<brpc::ProgressiveAttachment> attachment;
        brpc::SocketUniquePtr socket;
        butil::IOBuf pending;
        std::size_t offset = 0;
        Clock::time_point retryAt{};
        Clock::time_point lastProgress = Clock::now();
        std::uint64_t progressRevision = 0;
        std::optional<std::uint64_t> failedCoolingRevision;
        bool activated = false;
        bool queued = false;
        bool working = false;
        bool stopped = false;
        bool producerFinished = false;
        bool abortIssued = false;
        bool finished = false;
    };
    struct SendQueue
    {
        std::mutex mutex;
        std::condition_variable changed;
        std::vector<std::shared_ptr<SendState>> active;
        std::deque<std::shared_ptr<SendState>> ready;
        std::size_t bufferedBytes = 0;
        bool stopping = false;
    };
    static bool HasFreeBlock(const ResponseBody& body)
    {
        return std::ranges::any_of(body.blocks, [](const auto& block) { return !block.held; });
    }
    // 以下调度元数据只在队列锁下读取；IO、Spill、Write、连接失败和 PA 析构一律在锁外。
    static bool CoolingDue(const SendState& state, Clock::time_point now)
    {
        return state.body->result.body.IsMemory() && state.offset < state.body->result.ByteSize() &&
               now - state.lastProgress >= std::chrono::milliseconds(100) &&
               state.failedCoolingRevision != state.progressRevision;
    }
    static void QueueLocked(SendQueue& queue, const std::shared_ptr<SendState>& state)
    {
        if (state->activated && !state->finished && !state->queued && !state->working) {
            queue.ready.push_back(state);
            state->queued = true;
            queue.changed.notify_one();
        }
    }
    static void AbortSocket(const SendState& state)
    {
        if (state.socket) {
            state.socket->SetFailed(ECANCELED, "HTTP 结果发送未完成");
            // SetFailed 不关闭仍被引用的 fd，也不保证 KeepWrite 丢弃已接纳缓冲。
            // 独立 Socket 引用防止 fd 回收复用；shutdown 唤醒原连接的真实发送尾部。
            const auto descriptor = state.socket->fd();
            if (descriptor >= 0) {
                ::shutdown(descriptor, SHUT_RDWR);
            }
        }
    }
    enum class SendEnd
    {
        kProductionComplete,
        kAbortConnection,
    };
    static void FinishSend(
        const std::shared_ptr<SendQueue>& queue, const std::shared_ptr<SendState>& state, SendEnd end
    )
    {
        bool abort = false;
        {
            std::lock_guard<std::mutex> lock(queue->mutex);
            // 生产结束只表示不再读取正文；准确连接与结果资源仍登记到所有块的真实尾部。
            state->producerFinished = true;
            if (end == SendEnd::kAbortConnection && !state->abortIssued) {
                state->abortIssued = true;
                abort = true;
            }
        }
        if (abort) {
            AbortSocket(*state);
        }
        state->pending.clear();
        state->attachment.reset();
        std::shared_ptr<ResponseBody> retired;
        {
            std::lock_guard<std::mutex> lock(queue->mutex);
            state->working = false;
            const bool drained =
                std::ranges::none_of(state->body->blocks, [](const auto& block) { return block.held; });
            if (drained) {
                state->finished = true;
                std::erase(queue->active, state);
                retired = std::move(state->body);
            }
            queue->changed.notify_all();
        }
        // 冷租约的销毁可能删除文件，不在队列锁内释放结果。
    }
    static void ReturnBlock(
        const std::shared_ptr<SendQueue>& queue, const std::shared_ptr<ResponseBody>& body,
        const std::weak_ptr<SendState>& weakState, std::size_t index, std::uint64_t generation
    )
    {
        std::lock_guard<std::mutex> lock(queue->mutex);
        auto& block = body->blocks[index];
        if (!block.held || block.generation != generation) {
            return;
        }
        queue->bufferedBytes -= block.size;
        block.held = false;
        if (auto state = weakState.lock(); state && !state->finished) {
            ++state->progressRevision;
            state->lastProgress = Clock::now();
        }
        // 删除器不分配队列节点；worker 被唤醒后自行扫描可运行状态。
        queue->changed.notify_all();
    }
    static void PumpSend(const std::shared_ptr<SendQueue>& queue, const std::shared_ptr<SendState>& state)
    {
        bool stopped;
        bool cool;
        std::uint64_t revision;
        {
            std::lock_guard<std::mutex> lock(queue->mutex);
            stopped = state->stopped || queue->stopping;
            cool = CoolingDue(*state, Clock::now());
            revision = state->progressRevision;
        }
        if (stopped || state->producerFinished) {
            const auto end = stopped ? SendEnd::kAbortConnection : SendEnd::kProductionComplete;
            FinishSend(queue, state, end);
            return;
        }
        if (cool) {
            // IOBuffer 只借独立发送块，worker 独占源 Payload，此时可以安全转换驻留。
            const auto failure = state->body->result.Cool();
            std::lock_guard<std::mutex> lock(queue->mutex);
            if (failure) {
                state->failedCoolingRevision = revision;
            }
            state->working = false;
            QueueLocked(*queue, state);
            return;
        }
        if (state->offset == state->body->result.ByteSize() && state->pending.empty()) {
            FinishSend(queue, state, SendEnd::kProductionComplete);
            return;
        }
        if (state->pending.empty()) {
            std::size_t index = 0;
            std::size_t length;
            std::uint64_t generation;
            {
                std::lock_guard<std::mutex> lock(queue->mutex);
                while (index < state->body->blocks.size() && state->body->blocks[index].held) {
                    ++index;
                }
                if (index == state->body->blocks.size()) {
                    state->working = false;
                    queue->changed.notify_all();
                    return;
                }
                auto& block = state->body->blocks[index];
                length = std::min(block.bytes.size(), state->body->result.ByteSize() - state->offset);
                block.size = length;
                block.held = true;
                generation = ++block.generation;
                queue->bufferedBytes += length;
            }
            auto body = state->body;
            std::size_t read = 0;
            std::string error;
            if (!body->result.body.Read(state->offset, body->blocks[index].bytes.data(), length, read, error) ||
                read != length) {
                ReturnBlock(queue, body, state, index, generation);
                ERRLOG("HTTP 结果读取失败：%s", error.c_str());
                FinishSend(queue, state, SendEnd::kAbortConnection);
                return;
            }
            butil::IOBuf block;
            const std::weak_ptr<SendState> weakState = state;
            const std::weak_ptr<SendQueue> weakQueue = queue;
            if (block.append_user_data(
                    body->blocks[index].bytes.data(), length,
                    [weakQueue, body, weakState, index, generation](void*) {
                        if (auto queue = weakQueue.lock()) {
                            ReturnBlock(queue, body, weakState, index, generation);
                        }
                    }
                ) != 0) {
                ReturnBlock(queue, body, state, index, generation);
                FinishSend(queue, state, SendEnd::kAbortConnection);
                return;
            }
            state->pending = std::move(block);
        }
        const auto length = state->pending.size();
        const auto written = state->attachment->Write(state->pending);
        const auto writeError = errno;
        if (written != 0 && writeError != brpc::EOVERCROWDED) {
            FinishSend(queue, state, SendEnd::kAbortConnection);
            return;
        }
        if (written == 0) {
            state->offset += length;
            // 析构可能同步执行删除器，不能持队列锁。
            state->pending.clear();
        }
        {
            std::lock_guard<std::mutex> lock(queue->mutex);
            state->working = false;
            state->retryAt = written == 0 ? Clock::time_point{} : Clock::now() + std::chrono::milliseconds(10);
            if (written == 0 && (state->offset == state->body->result.ByteSize() || HasFreeBlock(*state->body))) {
                QueueLocked(*queue, state);
            }
            queue->changed.notify_all();
        }
    }
    static void SendWorker(const std::shared_ptr<SendQueue>& queue)
    {
        for (;;) {
            std::shared_ptr<SendState> state;
            {
                std::unique_lock<std::mutex> lock(queue->mutex);
                for (;;) {
                    const auto now = Clock::now();
                    for (const auto& candidate : queue->active) {
                        if (!candidate->activated || candidate->working || candidate->queued || candidate->finished) {
                            continue;
                        }
                        const bool stopRequested = queue->stopping || candidate->stopped;
                        if (candidate->producerFinished) {
                            const bool drained = std::ranges::none_of(candidate->body->blocks, [](const auto& block) {
                                return block.held;
                            });
                            if (drained || (stopRequested && !candidate->abortIssued)) {
                                QueueLocked(*queue, candidate);
                            }
                            continue;
                        }
                        const bool hasPendingWrite = !candidate->pending.empty();
                        const bool retryDue = hasPendingWrite && now >= candidate->retryAt;
                        if (stopRequested || retryDue || CoolingDue(*candidate, now) ||
                            (!hasPendingWrite && (candidate->offset == candidate->body->result.ByteSize() ||
                                                  HasFreeBlock(*candidate->body)))) {
                            QueueLocked(*queue, candidate);
                        }
                    }
                    if (!queue->ready.empty()) {
                        state = std::move(queue->ready.front());
                        queue->ready.pop_front();
                        state->queued = false;
                        if (state->finished) {
                            state.reset();
                            continue;
                        }
                        state->working = true;
                        break;
                    }
                    if (queue->stopping && queue->active.empty()) {
                        return;
                    }
                    queue->changed.wait_for(lock, std::chrono::milliseconds(10));
                }
            }
            try {
                PumpSend(queue, state);
            } catch (const std::exception& error) {
                ERRLOG("HTTP 结果发送异常：%s", error.what());
                FinishSend(queue, state, SendEnd::kAbortConnection);
            } catch (...) {
                ERRLOG("HTTP 结果发送发生未知异常");
                FinishSend(queue, state, SendEnd::kAbortConnection);
            }
        }
    }
    bool StartSenders()
    {
        sendQueue->stopping = false;
        try {
            for (auto& worker : sendWorkers) {
                worker = std::thread([queue = sendQueue] { SendWorker(queue); });
            }
        } catch (...) {
            StopSenders();
            JoinSenders();
            return false;
        }
        return true;
    }
    void StopSenders()
    {
        std::vector<std::shared_ptr<SendState>> active;
        {
            std::lock_guard<std::mutex> lock(sendQueue->mutex);
            sendQueue->stopping = true;
            active = sendQueue->active;
            for (const auto& state : active) {
                state->stopped = true;
            }
            sendQueue->changed.notify_all();
        }
        for (const auto& state : active) {
            AbortSocket(*state);
        }
    }
    void JoinSenders()
    {
        for (auto& worker : sendWorkers) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }
    static void ActivateSend(const std::shared_ptr<SendQueue>& queue, const std::shared_ptr<SendState>& state) noexcept
    {
        try {
            std::lock_guard<std::mutex> lock(queue->mutex);
            // 队列分配成功后才发布可调度状态；失败时仍只有本线程拥有完成权。
            queue->ready.push_back(state);
            state->activated = true;
            state->queued = true;
            queue->changed.notify_one();
        } catch (...) {
            FinishSend(queue, state, SendEnd::kAbortConnection);
        }
    }
    std::shared_ptr<SendState> WriteBody(
        brpc::Controller& controller, GatewayHttpResponse response, std::shared_ptr<Admission> admission,
        const std::shared_ptr<ReceiveState>& receive
    )
    {
        auto body = std::make_shared<ResponseBody>();
        body->admission = std::move(admission);
        if (auto* ordinary = std::get_if<std::string>(&response.body)) {
            body->result = JobResult(payload::Payload(std::move(*ordinary)));
            const auto& bytes = body->result.body.MemoryBytes();
            if (!bytes.empty() && controller.response_attachment().append_user_data(
                                      const_cast<char*>(bytes.data()), bytes.size(), [body](void*) {}
                                  ) != 0) {
                throw std::runtime_error("HTTP 普通正文缓冲交付失败");
            }
            response.body = std::string{};
            WriteResponse(controller, std::move(response));
            return {};
        }
        body->result = std::get<JobResult>(std::move(response.body));
        if (receive->StopRequested()) {
            controller.CloseConnection("HTTP 完整结果交付前已断连或正在停止");
            return {};
        }
        for (auto& block : body->blocks) {
            block.bytes.resize(std::min(kSendBlockBytes, body->result.ByteSize()));
        }
        auto state = std::make_shared<SendState>();
        state->body = std::move(body);
        // 仅在此协议边界提取准确连接引用，随后不保留 Controller 或按 endpoint 重新查找。
        auto* socket = brpc::ControllerPrivateAccessor(&controller).get_sending_socket();
        if (socket == nullptr) {
            throw std::runtime_error("HTTP 结果发送缺少准确连接");
        }
        socket->ReAddress(&state->socket);
        state->attachment = controller.CreateProgressiveAttachment(brpc::FORCE_STOP);
        if (!state->attachment) {
            throw std::runtime_error("HTTP 渐进结果发送建立失败");
        }
        state->attachment->NotifyOnStopped(brpc::NewCallback<std::weak_ptr<SendQueue>, std::weak_ptr<SendState>>(
            [](std::weak_ptr<SendQueue> weakQueue, std::weak_ptr<SendState> weakState) {
                if (auto queue = weakQueue.lock()) {
                    std::lock_guard<std::mutex> lock(queue->mutex);
                    if (auto sending = weakState.lock(); sending && !sending->finished && !sending->producerFinished) {
                        sending->stopped = true;
                        queue->changed.notify_all();
                    }
                }
            },
            sendQueue, state
        ));
        bool rejected;
        {
            std::lock_guard<std::mutex> lock(sendQueue->mutex);
            rejected = state->stopped || sendQueue->stopping;
            if (!rejected) {
                sendQueue->active.push_back(state);
            }
        }
        if (rejected) {
            // 与 worker 退出共用登记锁，禁止 Stop 后再发布无人处理的发送状态。
            controller.CloseConnection("HTTP 结果发送登记前已断连或停止");
            return {};
        }
        response.body = std::string{};
        try {
            WriteResponse(controller, std::move(response));
        } catch (...) {
            FinishSend(sendQueue, state, SendEnd::kAbortConnection);
            throw;
        }
        return state;
    }

    Impl(HttpServerOptions optionsValue, Handler handlerValue)
        : options(std::move(optionsValue))
        , handler(std::move(handlerValue))
        , ingress(std::make_shared<Ingress>(options))
        , apiService(*this)
    {
        ValidateHttpServerOptions(options);
        brpc::ServiceOptions serviceOptions;
        serviceOptions.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
        serviceOptions.allow_default_url = true;
        serviceOptions.enable_progressive_read = true;
        if (server.AddService(&apiService, serviceOptions) != 0) {
            throw std::runtime_error("brpc HTTP 服务注册失败");
        }
        server.MaxConcurrencyOf(&apiService, "default_method") = 0;
    }

    bool RegisterReceive(const std::shared_ptr<ReceiveState>& state)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (stopping) {
            return false;
        }
        std::erase_if(receivers, [](const auto& value) { return value.expired(); });
        receivers.push_back(state);
        return true;
    }

    struct ParsedHeaders
    {
        HttpRoute route;
        std::optional<std::size_t> expectedLength{0};
        std::optional<execution_contract::PayloadEncoding> inputEncoding;
        execution_contract::PayloadEncoding requestedOutputEncoding = execution_contract::PayloadEncoding::kUnspecified;
    };

    std::optional<ParsedHeaders> ParseRequestHeaders(brpc::Controller& controller) const
    {
        const auto& header = controller.http_request();
        auto route = ResolveHttpRoute(brpc::HttpMethod2Str(header.method()), header.uri().path());
        if (const auto* error = std::get_if<HttpRouteError>(&route)) {
            auto response = MakeHttpErrorResponse(error->status, error->code, error->message);
            WARNLOG(
                "HTTP 路由拒绝：method=%s path=%s http_status=%d 原因=%s", brpc::HttpMethod2Str(header.method()),
                header.uri().path().c_str(), error->status, error->message.c_str()
            );
            if (!error->allow.empty()) {
                response.headers.emplace_back("Allow", error->allow);
            }
            controller.http_response().SetHeader("Connection", "close");
            WriteResponse(controller, std::move(response));
            return std::nullopt;
        }
        ParsedHeaders parsed;
        parsed.route = std::get<HttpRoute>(std::move(route));
        const auto* contentEncoding = header.GetHeader("Content-Encoding");
        if (contentEncoding && Normalize(*contentEncoding) != "identity") {
            Reject(controller, 415, "请求正文仅支持 identity 编码");
            return std::nullopt;
        }
        const auto* transferEncoding = header.GetHeader("Transfer-Encoding");
        const auto* contentLength = header.GetHeader("Content-Length");
        if (transferEncoding) {
            if (Normalize(*transferEncoding) != "chunked" || contentLength) {
                Reject(controller, 400, "HTTP 正文分帧头无效");
                return std::nullopt;
            }
            parsed.expectedLength = std::nullopt;
        } else if (contentLength) {
            const auto value = Trim(*contentLength);
            std::size_t length = 0;
            const auto converted = std::from_chars(value.data(), value.data() + value.size(), length);
            if (value.empty() || converted.ec != std::errc{} || converted.ptr != value.data() + value.size()) {
                Reject(controller, 400, "Content-Length 必须为有效的非负整数");
                return std::nullopt;
            }
            parsed.expectedLength = length;
        }
        const bool isSubmit = parsed.route.action == HttpAction::kInvokePlugin;
        if (!isSubmit) {
            if (parsed.expectedLength && *parsed.expectedLength != 0) {
                Reject(controller, 400, "此接口不接受请求正文");
                return std::nullopt;
            }
            return parsed;
        }
        const auto contentType = Normalize(header.content_type());
        if (contentType.empty()) {
            Reject(controller, 400, "提交缺少 Content-Type");
            return std::nullopt;
        }
        if (const auto* accept = header.GetHeader("Accept")) {
            const auto value = Normalize(*accept);
            if (value != "*/*") {
                const auto encoding = ParseHttpPayloadEncoding(value);
                if (!encoding || value.find_first_of(";,") != std::string::npos) {
                    Reject(controller, 406, "Accept 必须指定单一受支持的媒体类型，不支持列表或参数");
                    return std::nullopt;
                }
                parsed.requestedOutputEncoding = *encoding;
            }
        }
        parsed.inputEncoding = ParseHttpPayloadEncoding(contentType);
        if (!parsed.inputEncoding) {
            Reject(controller, 415, "Content-Type 必须为单一受支持的正文类型");
            return std::nullopt;
        }
        if (parsed.expectedLength && *parsed.expectedLength > options.payloadMaxLength) {
            Reject(controller, 413, "请求正文超过单请求容量");
            return std::nullopt;
        }
        return parsed;
    }

    bool ReceiveRequestBody(
        brpc::Controller& controller, const std::shared_ptr<ReceiveState>& receive, const std::string& pluginId,
        std::string& body
    )
    {
        if (!RegisterReceive(receive)) {
            controller.CloseConnection("HTTP 已停止接收");
            return false;
        }
        controller.request_will_be_read_progressively();
        // socket 失败时 Controller 仍保活 RPA，不能只等读取器析构通知接收结束。
        controller.NotifyOnCancel(brpc::NewCallback<std::weak_ptr<ReceiveState>>(
            // NOLINTNEXTLINE(performance-unnecessary-value-param): NewCallback 要求按值接收绑定参数。
            [](std::weak_ptr<ReceiveState> state) {
                if (auto receiving = state.lock()) {
                    receiving->Cancel();
                }
            },
            receive
        ));
        // 安装可同步触发 OnEndOfMessage；读取器只记录状态，完成权仍在本回调。
        if (!receive->Initialize()) {
            controller.CloseConnection("HTTP 正文初始化期间已断连或停止");
            return false;
        }
        controller.ReadProgressiveAttachmentBy(new Reader(receive, ingress));
        if (!receive->Wait(body)) {
            WARNLOG("HTTP 正文未完整接收、超过期限或已停止：plugin_id=%s", pluginId.c_str());
            controller.CloseConnection("HTTP 正文未完整接收、超过期限或已停止");
            return false;
        }
        return true;
    }

    void Dispatch(brpc::Controller* controller, google::protobuf::Closure* done)
    {
        brpc::ClosureGuard completion(done);
        const auto deadline = Clock::now() + options.receiveTimeout;
        if (controller->request_protocol() != brpc::PROTOCOL_HTTP) {
            controller->CloseConnection("北向入口仅支持 HTTP/1");
            return;
        }
        if (controller->http_request().major_version() != 1) {
            Reject(*controller, 400, "北向入口仅支持 HTTP/1");
            return;
        }
        // admission 比 request 先声明，异常或提前返回也先释放拥有的正文，再归还容量。
        std::shared_ptr<Admission> admission;
        std::shared_ptr<ReceiveState> receive;
        GatewayHttpRequest request;
        try {
            auto parsed = ParseRequestHeaders(*controller);
            if (!parsed) {
                return;
            }
            const auto group = GroupOf(parsed->route.action);
            const bool isSubmit = parsed->route.action == HttpAction::kInvokePlugin;
            admission = std::make_shared<Admission>(ingress, group, parsed->expectedLength.value_or(0));
            if (!admission->Granted()) {
                Reject(*controller, 503, "HTTP 正在停止或应用接纳容量已满");
                return;
            }
            const auto maxBodyLength = isSubmit ? options.payloadMaxLength : 0;
            const ReceiveLimits limits{maxBodyLength, parsed->expectedLength, deadline};
            receive = std::make_shared<ReceiveState>(admission, limits);
            request.route = std::move(parsed->route);
            request.inputEncoding = parsed->inputEncoding;
            request.requestedOutputEncoding = parsed->requestedOutputEncoding;
            if (!ReceiveRequestBody(*controller, receive, request.route.pluginId, request.body)) {
                return;
            }
            request.receivedAt = Clock::now();
            request.stopRequested = [receive] { return receive->StopRequested(); };
            request.inputTransferred = [admission] { admission->ReleaseBody(); };
            if (group == EntryGroup::kProbe) {
                GatewayHttpResponse response;
                if (ready.load()) {
                    response.status = 200;
                    response.body = nlohmann::json{{"status", "ok"}}.dump();
                } else {
                    response = ErrorResponse(503, "服务尚未就绪");
                }
                WriteResponse(*controller, std::move(response));
                return;
            }
            GatewayHttpResponse response =
                handler ? handler(std::move(request)) : ErrorResponse(404, "HTTP 路径不存在");
            if (receive->StopRequested()) {
                controller->CloseConnection("HTTP 同步调用已断连或正在停止");
                return;
            }
            auto sending = WriteBody(*controller, std::move(response), admission, receive);
            if (sending) {
                // done 可销毁 Controller；此后所有路径只使用发送状态与独立连接引用。
                auto* completed = completion.release();
                try {
                    completed->Run();
                } catch (...) {
                    FinishSend(sendQueue, sending, SendEnd::kAbortConnection);
                    return;
                }
                ActivateSend(sendQueue, sending);
                return;
            }
        } catch (const std::exception& error) {
            ERRLOG("HTTP 业务处理抛出异常：%s", error.what());
            Reject(*controller, 500, "HTTP 业务处理异常");
        } catch (...) {
            ERRLOG("HTTP 业务处理发生未知异常");
            Reject(*controller, 500, "HTTP 业务处理异常");
        }
    }

    std::shared_ptr<SendQueue> sendQueue = std::make_shared<SendQueue>();
    std::array<std::thread, kSendWorkers> sendWorkers;
    HttpServerOptions options;
    Handler handler;
    std::shared_ptr<Ingress> ingress;
    std::mutex lifecycle;
    std::mutex joinMutex;
    std::mutex mutex;
    std::vector<std::weak_ptr<ReceiveState>> receivers;
    std::atomic<bool> ready{true};
    bool started = false;
    bool closed = false;
    bool stopping = false;
    // Server 析构早于其借用的适配器；HTTP 及正文尾部已在外层排空。
    ApiService apiService;
    brpc::Server server;
};

HttpServer::HttpServer(HttpServerOptions options, Handler handler)
    : m_impl(std::make_unique<Impl>(std::move(options), std::move(handler)))
{
}
HttpServer::~HttpServer()
{
    Stop();
    Join();
}

bool HttpServer::Start(int port)
{
    std::lock_guard<std::mutex> lock(m_impl->lifecycle);
    if (m_impl->closed || m_impl->started || port <= 0 || port > 65535) {
        return false;
    }
    brpc::ServerOptions options;
    options.has_builtin_services = false;
    options.num_threads = 0;
    options.enabled_protocols = "http";
    options.max_concurrency = 0;
    options.method_max_concurrency = 0;
    options.idle_timeout_sec = static_cast<int>(m_impl->options.idleTimeout.count() / 1000);
    // 渐进入口关闭原生限流；头阶段由 DCP 按业务组取得许可。
    const auto endpoint = m_impl->options.listenAddress + ":" + std::to_string(port);
    if (!m_impl->StartSenders()) {
        return false;
    }
    if (m_impl->server.Start(endpoint.c_str(), &options) != 0) {
        m_impl->StopSenders();
        m_impl->JoinSenders();
        return false;
    }
    m_impl->started = true;
    return true;
}

void HttpServer::SetReady(bool ready)
{
    m_impl->ready.store(ready);
}

void HttpServer::Stop()
{
    std::lock_guard<std::mutex> lifecycleLock(m_impl->lifecycle);
    if (m_impl->closed) {
        return;
    }
    m_impl->closed = true;
    m_impl->ready.store(false);
    {
        std::lock_guard<std::mutex> ingressLock(m_impl->ingress->mutex);
        m_impl->ingress->stopping = true;
    }
    std::vector<std::shared_ptr<Impl::ReceiveState>> receivers;
    {
        std::lock_guard<std::mutex> stateLock(m_impl->mutex);
        m_impl->stopping = true;
        for (const auto& weak : m_impl->receivers) {
            if (auto receiver = weak.lock()) {
                receivers.push_back(std::move(receiver));
            }
        }
    }
    // 不在登记锁内进入请求状态锁，避免与回调资源归还形成锁环。
    for (const auto& receiver : receivers) {
        receiver->Stop();
    }
    m_impl->StopSenders();
    if (m_impl->started) {
        m_impl->server.Stop(0);
    }
}

void HttpServer::Join()
{
    std::lock_guard<std::mutex> lock(m_impl->joinMutex);
    if (m_impl->started) {
        m_impl->server.Join();
    }
    m_impl->JoinSenders();
    {
        std::unique_lock<std::mutex> ingressLock(m_impl->ingress->mutex);
        m_impl->ingress->drained.wait(ingressLock, [this] {
            const auto& ingress = *m_impl->ingress;
            return ingress.readers == 0 && ingress.reservedBytes == 0 &&
                   std::all_of(ingress.counts.begin(), ingress.counts.end(), [](auto count) { return count == 0; });
        });
    }
}
HttpSendSnapshot HttpServer::SendSnapshot() const
{
    std::lock_guard<std::mutex> lock(m_impl->sendQueue->mutex);
    return {m_impl->sendQueue->bufferedBytes, m_impl->sendQueue->active.size()};
}
}  // namespace dcp

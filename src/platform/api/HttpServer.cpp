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
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <brpc/callback.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/progressive_reader.h>
#include <brpc/server.h>
#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <butil/strings/string_util.h>
#include <nlohmann/json.hpp>

#include "HttpRoute.h"
#include "http_gateway.pb.h"

namespace dcp {
namespace {
using Clock = std::chrono::steady_clock;
constexpr std::size_t kResultReadChunkBytes = 64 * 1024;

enum class EntryGroup : std::size_t
{
    kPlugins,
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
    GatewayHttpResponse output;
    output.status = status;
    output.body = nlohmann::json{{"error", {{"message", message}}}}.dump();
    return output;
}

void WriteResponse(brpc::Controller& controller, GatewayHttpResponse response)
{
    auto& header = controller.http_response();
    header.set_status_code(response.status);
    header.set_content_type(response.contentType);
    for (const auto& [name, value] : response.headers) {
        header.SetHeader(name, value);
    }
    controller.response_attachment().append(response.body);
}

void Reject(brpc::Controller& controller, int status, const std::string& message)
{
    // 头阶段拒绝可能留下未消费正文，关闭连接以保持后续请求边界。
    controller.http_response().SetHeader("Connection", "close");
    WriteResponse(controller, ErrorResponse(status, message));
}

EntryGroup GroupOf(HttpAction action)
{
    switch (action) {
        case HttpAction::kListPlugins:
        case HttpAction::kDescribePlugin:
        case HttpAction::kInvokePlugin:
            return EntryGroup::kPlugins;
        case HttpAction::kMetrics:
            return EntryGroup::kMetrics;
        case HttpAction::kProbe:
            return EntryGroup::kProbe;
    }
    return EntryGroup::kReject;
}

std::optional<execution_contract::PayloadEncoding> ParseNormalizedEncoding(std::string_view value)
{
    using execution_contract::PayloadEncoding;
    if (value == "application/json" || value == "application/json; charset=utf-8" ||
        value == "application/json;charset=utf-8") {
        return PayloadEncoding::kJson;
    }
    if (value == "application/x-protobuf") {
        return PayloadEncoding::kProtobuf;
    }
    if (value == "application/octet-stream") {
        return PayloadEncoding::kBinary;
    }
    return std::nullopt;
}

void ValidateOptions(const HttpServerOptions& options)
{
    const auto positiveDuration = [](std::chrono::milliseconds value) {
        return value.count() > 0 && value.count() <= INT_MAX;
    };
    if (options.listenAddress.empty()) {
        throw std::invalid_argument("HTTP listenAddress 不能为空");
    }
    if (options.maxConcurrency == 0 || options.maxConcurrency > INT_MAX) {
        throw std::invalid_argument("HTTP maxConcurrency 必须在 1 至 INT_MAX 之间");
    }
    if (options.payloadMaxLength == 0 || options.payloadMaxLength > kMaxHttpInputBytes) {
        throw std::invalid_argument("HTTP payloadMaxLength 必须在 1 字节至 4 MiB 之间");
    }
    if (options.maxBufferedPayloadSize < options.payloadMaxLength || options.maxBufferedPayloadSize > INT_MAX) {
        throw std::invalid_argument("HTTP maxBufferedPayloadSize 必须不小于 payloadMaxLength，且不超过 INT_MAX 字节");
    }
    if (!positiveDuration(options.idleTimeout) || options.idleTimeout.count() % 1000 != 0) {
        throw std::invalid_argument("HTTP idleTimeout 必须为 1 至 INT_MAX 毫秒，且为整数秒");
    }
    if (!positiveDuration(options.receiveTimeout)) {
        throw std::invalid_argument("HTTP receiveTimeout 必须为 1 至 INT_MAX 毫秒");
    }
    if (!positiveDuration(options.downloadTimeout)) {
        throw std::invalid_argument("HTTP downloadTimeout 必须为 1 至 INT_MAX 毫秒");
    }
}
}  // namespace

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

    class StatusService final : public platform::http::status
    {
    public:
        explicit StatusService(Impl& owner)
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
        std::array<std::size_t, 2> counts{};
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
            m_granted = !m_ingress->stopping &&
                        (!businessGroup || m_ingress->counts[index] < m_ingress->maxConcurrency) &&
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
        ReceiveState(
            std::shared_ptr<Admission> admission, ReceiveLimits limits,
            const std::shared_ptr<memory::MemoryBudget>& budget
        )
            : m_admission(std::move(admission))
            , m_limits(limits)
        {
            const auto initialCapacity = m_limits.expectedLength.value_or(0);
            if (budget) {
                auto acquired = budget->TryAcquire(initialCapacity * 2 + 32);
                if (!acquired) {
                    m_outcome = Outcome::kFailed;
                    return;
                }
                m_memory = std::move(*acquired);
            }
            m_body.reserve(initialCapacity);
            if (m_memory) {
                (void)m_memory.Resize(m_body.capacity() + 1);
            }
        }
        bool Ready() const noexcept { return m_outcome == Outcome::kReceiving; }
        butil::Status Append(const void* data, std::size_t length) noexcept
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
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
                return butil::Status(ENOBUFS, "HTTP 共享正文预算不足");
            }
            try {
                const auto required = m_body.size() + length;
                if (required > m_body.capacity()) {
                    const auto next = std::min(m_limits.maxLength, std::max(required, m_body.capacity() * 2));
                    // reserve 时旧缓冲与新缓冲短暂共存；先覆盖峰值，再收缩到实际 capacity。
                    if (m_memory && !m_memory.Resize(m_body.capacity() + next * 2 + 32)) {
                        Finish(Outcome::kFailed);
                        return butil::Status(ENOBUFS, "进程受管内存不足，停止接收正文");
                    }
                    m_body.reserve(next);
                    if (m_memory) {
                        (void)m_memory.Resize(m_body.capacity() + 1);
                    }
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
            std::lock_guard<bthread::Mutex> lock(m_mutex);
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
        bool Wait(std::string& output, memory::MemoryLease& memory)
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
            memory = std::move(m_memory);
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
        memory::MemoryLease m_memory;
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

    /** @brief 完整固定长度正文及其所有权；IOBuf 最后引用退出后才归还文件与字节许可。 */
    struct ResultBody
    {
        std::shared_ptr<Admission> admission;
        std::unique_ptr<JobResultLease> lease;
        memory::MemoryLease memory;
        std::vector<char> bytes;
    };

    static void RejectResult(
        brpc::Controller& controller, const GatewayHttpResponse& response, int status, const std::string& message
    )
    {
        std::string code = "storage_error";
        if (status == 503) {
            code = "resource_exhausted";
        } else if (status == 504) {
            code = "timeout";
        }
        nlohmann::json error{
            {"error", {{"code", code}, {"message", message}, {"stage", "storage"}, {"execution_may_continue", false}}}
        };
        if (response.invocation) {
            error["job_id"] = response.invocation->jobId;
            error["request_id"] = response.invocation->requestId;
        }
        GatewayHttpResponse failure;
        failure.status = status;
        failure.body = error.dump();
        WriteResponse(controller, std::move(failure));
    }

    void WriteResult(
        brpc::Controller& controller, GatewayHttpResponse response, std::shared_ptr<Admission> admission,
        const std::shared_ptr<ReceiveState>& receive
    )
    {
        const auto deadline = Clock::now() + options.downloadTimeout;
        const auto size = response.result->Size();
        auto body = std::make_shared<ResultBody>();
        body->admission = std::move(admission);
        body->lease = std::move(response.result);
        if (options.memoryBudget) {
            while (true) {
                auto acquired = options.memoryBudget->TryAcquire(size + 1, memory::MemoryPriority::kCritical);
                if (acquired) {
                    body->memory = std::move(*acquired);
                    break;
                }
                if (receive->StopRequested()) {
                    controller.CloseConnection("HTTP 等待发送内存时已断连或正在停止");
                    return;
                }
                if (Clock::now() >= deadline) {
                    RejectResult(controller, response, 504, "HTTP 等待完整结果发送空间超过期限");
                    return;
                }
                bthread_usleep(1000);
            }
        }
        body->bytes.resize(size);
        std::size_t offset = 0;
        while (offset < size) {
            if (receive->StopRequested()) {
                controller.CloseConnection("HTTP 完整结果准备已断连或正在停止");
                return;
            }
            if (Clock::now() >= deadline) {
                RejectResult(controller, response, 504, "HTTP 完整结果准备超过期限");
                return;
            }
            std::size_t bytes = 0;
            std::string error;
            const auto capacity = std::min(kResultReadChunkBytes, size - offset);
            if (!body->lease->Read(offset, body->bytes.data() + offset, capacity, bytes, error) || bytes == 0) {
                body->lease->MarkReadFailed();
                RejectResult(controller, response, 500, "HTTP 完整结果读取失败");
                return;
            }
            offset += bytes;
        }
        if (receive->StopRequested()) {
            controller.CloseConnection("HTTP 完整结果交付前已断连或正在停止");
            return;
        }
        if (Clock::now() >= deadline) {
            RejectResult(controller, response, 504, "HTTP 完整结果准备超过期限");
            return;
        }
        // 普通 HTTP 响应由 brpc 生成 Content-Length；不组合 chunked 与 Content-Length，也不增加业务头。
        // IOBuf 的拥有型删除器保留正文、文件和许可到 socket 写入队列真正释放，不复制完整正文。
        if (size != 0 && controller.response_attachment().append_user_data(
                             body->bytes.data(), size, [body](void*) mutable { body.reset(); }
                         ) != 0) {
            RejectResult(controller, response, 500, "HTTP 完整结果缓冲交付失败");
            return;
        }
        WriteResponse(controller, std::move(response));
    }

    Impl(HttpServerOptions optionsValue, Handler handlerValue)
        : options(std::move(optionsValue))
        , handler(std::move(handlerValue))
        , ingress(std::make_shared<Ingress>(options))
        , apiService(*this)
        , statusService(*this)
    {
        ValidateOptions(options);
        brpc::ServiceOptions serviceOptions;
        serviceOptions.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
        serviceOptions.allow_default_url = true;
        serviceOptions.enable_progressive_read = true;
        if (server.AddService(&apiService, serviceOptions) != 0 ||
            server.AddService(&statusService, serviceOptions) != 0) {
            throw std::runtime_error("brpc HTTP 服务注册失败");
        }
        server.MaxConcurrencyOf(&apiService, "default_method") = 0;
        server.MaxConcurrencyOf(&statusService, "default_method") = 0;
    }

    bool RegisterReceive(const std::shared_ptr<ReceiveState>& state)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (stopping) {
            return false;
        }
        receivers.erase(
            std::remove_if(receivers.begin(), receivers.end(), [](const auto& value) { return value.expired(); }),
            receivers.end()
        );
        receivers.push_back(state);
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
            const auto& header = controller->http_request();
            auto route = ResolveHttpRoute(brpc::HttpMethod2Str(header.method()), header.uri().path());
            if (const auto* error = std::get_if<HttpRouteError>(&route)) {
                GatewayHttpResponse response;
                response.status = error->status;
                response.body = nlohmann::json{{"error", {{"code", error->code}, {"message", error->message}}}}.dump();
                if (!error->allow.empty()) {
                    response.headers.emplace_back("Allow", error->allow);
                }
                controller->http_response().SetHeader("Connection", "close");
                WriteResponse(*controller, std::move(response));
                return;
            }
            request.route = std::get<HttpRoute>(std::move(route));
            const auto group = GroupOf(request.route.action);
            const auto* contentEncoding = header.GetHeader("Content-Encoding");
            if (contentEncoding && Normalize(*contentEncoding) != "identity") {
                Reject(*controller, 415, "请求正文仅支持 identity 编码");
                return;
            }
            const bool isSubmit = request.route.action == HttpAction::kInvokePlugin;
            std::optional<std::size_t> expectedLength{0};
            const auto* transferEncoding = header.GetHeader("Transfer-Encoding");
            const auto* contentLength = header.GetHeader("Content-Length");
            if (transferEncoding) {
                if (Normalize(*transferEncoding) != "chunked" || contentLength) {
                    Reject(*controller, 400, "HTTP 正文分帧头无效");
                    return;
                }
                expectedLength = std::nullopt;
            } else if (contentLength) {
                const auto value = Trim(*contentLength);
                std::size_t length = 0;
                const auto parsed = std::from_chars(value.data(), value.data() + value.size(), length);
                if (value.empty() || parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
                    Reject(*controller, 400, "Content-Length 必须为有效的非负整数");
                    return;
                }
                expectedLength = length;
            }
            if (!isSubmit && expectedLength && *expectedLength != 0) {
                Reject(*controller, 400, "此接口不接受请求正文");
                return;
            }
            if (isSubmit) {
                const auto contentType = Normalize(header.content_type());
                if (contentType.empty()) {
                    Reject(*controller, 400, "提交缺少 Content-Type");
                    return;
                }
                request.inputEncoding = ParseNormalizedEncoding(contentType);
                if (!request.inputEncoding) {
                    Reject(*controller, 415, "Content-Type 必须为单一受支持的正文类型");
                    return;
                }
                if (expectedLength && *expectedLength > options.payloadMaxLength) {
                    Reject(*controller, 413, "请求正文超过单请求容量");
                    return;
                }
            }
            admission = std::make_shared<Admission>(ingress, group, expectedLength.value_or(0));
            if (!admission->Granted()) {
                Reject(*controller, 503, "HTTP 正在停止或应用接纳容量已满");
                return;
            }
            const auto maxBodyLength = isSubmit ? options.payloadMaxLength : 0;
            const ReceiveLimits limits{maxBodyLength, expectedLength, deadline};
            receive = std::make_shared<ReceiveState>(admission, limits, options.memoryBudget);
            if (!receive->Ready()) {
                Reject(*controller, 503, "进程受管内存不足，未接纳 HTTP 正文");
                return;
            }
            if (!RegisterReceive(receive)) {
                controller->CloseConnection("HTTP 已停止接收");
                return;
            }
            controller->request_will_be_read_progressively();
            // socket 失败时 Controller 仍保活 RPA，不能只等读取器析构通知接收结束。
            controller->NotifyOnCancel(brpc::NewCallback<std::weak_ptr<ReceiveState>>(
                // NOLINTNEXTLINE(performance-unnecessary-value-param): NewCallback 要求按值接收绑定参数。
                [](std::weak_ptr<ReceiveState> state) {
                    if (auto receiving = state.lock()) {
                        receiving->Cancel();
                    }
                },
                receive
            ));
            // 安装可同步触发 OnEndOfMessage；读取器只记录状态，完成权仍在本回调。
            controller->ReadProgressiveAttachmentBy(new Reader(receive, ingress));
            if (!receive->Wait(request.body, request.inputMemory)) {
                controller->CloseConnection("HTTP 正文未完整接收、超过期限或已停止");
                return;
            }
            request.receivedAt = Clock::now();
            request.stopRequested = [receive] { return receive->StopRequested(); };
            request.inputTransferred = [admission] { admission->ReleaseBody(); };
            if (group == EntryGroup::kProbe) {
                GatewayHttpResponse response;
                const bool isReady = ready.load();
                response.status = isReady ? 200 : 503;
                response.body = nlohmann::json{{"status", isReady ? "ok" : "not_ready"}}.dump();
                WriteResponse(*controller, std::move(response));
                return;
            }
            GatewayHttpResponse response =
                handler ? handler(std::move(request)) : ErrorResponse(404, "HTTP 路径不存在");
            if (receive->StopRequested()) {
                controller->CloseConnection("HTTP 同步调用已断连或正在停止");
                return;
            }
            if (!response.result) {
                WriteResponse(*controller, std::move(response));
                return;
            }
            WriteResult(*controller, std::move(response), admission, receive);
        } catch (...) {
            if (controller) {
                Reject(*controller, 500, "HTTP 业务处理异常");
            }
        }
    }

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
    StatusService statusService;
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
    if (m_impl->server.Start(endpoint.c_str(), &options) != 0) {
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
    {
        std::unique_lock<std::mutex> ingressLock(m_impl->ingress->mutex);
        m_impl->ingress->drained.wait(ingressLock, [this] {
            const auto& ingress = *m_impl->ingress;
            return ingress.readers == 0 && ingress.reservedBytes == 0 &&
                   std::all_of(ingress.counts.begin(), ingress.counts.end(), [](auto count) { return count == 0; });
        });
    }
}
}  // namespace dcp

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
#include <thread>
#include <utility>
#include <vector>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/errno.pb.h>
#include <brpc/progressive_attachment.h>
#include <brpc/progressive_reader.h>
#include <brpc/server.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <nlohmann/json.hpp>

#include "HttpRoute.h"
#include "http_gateway.pb.h"

namespace dcp {
namespace {
using Clock = std::chrono::steady_clock;
constexpr std::size_t kDownloadChunkBytes = 64 * 1024;

enum class EntryGroup : std::size_t
{
    kPlugins,
    kJobs,
    kDownload,
    kProbe,
    kReject
};

std::string Normalize(std::string_view value)
{
    const auto first = value.find_first_not_of(" \t");
    if (first == std::string_view::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t");
    std::string output(value.substr(first, last - first + 1));
    for (auto& byte : output) {
        if (byte >= 'A' && byte <= 'Z') {
            byte = static_cast<char>(byte - 'A' + 'a');
        }
    }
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
    WriteResponse(controller, ErrorResponse(status, message));
    // 声明关闭连接；读取中的失败由 CloseConnection 在完成路径终止 socket。
    controller.http_response().SetHeader("Connection", "close");
}

EntryGroup GroupOf(HttpAction action)
{
    switch (action) {
        case HttpAction::kListPlugins:
        case HttpAction::kDescribePlugin:
        case HttpAction::kSubmitJob:
            return EntryGroup::kPlugins;
        case HttpAction::kQueryJob:
        case HttpAction::kCancelJob:
        case HttpAction::kMetrics:
            return EntryGroup::kJobs;
        case HttpAction::kDownloadResult:
            return EntryGroup::kDownload;
        case HttpAction::kProbe:
            return EntryGroup::kProbe;
    }
    return EntryGroup::kReject;
}

std::optional<execution_contract::PayloadEncoding> ParseEncoding(std::string_view contentType)
{
    using execution_contract::PayloadEncoding;
    const auto value = Normalize(contentType);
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
    if (options.listenAddress.empty() || options.maxConcurrency == 0 || options.maxConcurrency > INT_MAX ||
        options.payloadMaxLength == 0 || options.payloadMaxLength > INT_MAX ||
        options.maxBufferedPayloadSize < options.payloadMaxLength || options.maxBufferedPayloadSize > INT_MAX ||
        !positiveDuration(options.idleTimeout) || options.idleTimeout.count() % 1000 != 0 ||
        !positiveDuration(options.receiveTimeout) || !positiveDuration(options.downloadTimeout)) {
        throw std::invalid_argument("HTTP 接纳容量、正文容量与期限必须有效，空闲期限必须为整秒");
    }
}
}  // namespace

struct HttpServer::Impl
{
    struct Download;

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
        std::mutex mutex;
        std::condition_variable drained;
        std::array<std::size_t, 3> counts{};
        std::size_t reservedBytes = 0;
        std::size_t readers = 0;
        bool stopping = false;
    };

    /** @brief 一次头阶段接纳及接收/适配尾部的许可，所有字节预留由同一准入锁维护。 */
    class Admission
    {
    public:
        Admission(
            std::shared_ptr<Ingress> ingress, EntryGroup group, std::size_t bytes, const HttpServerOptions& options
        )
            : m_ingress(std::move(ingress))
            , m_group(group)
            , m_limit(options.maxBufferedPayloadSize)
        {
            std::lock_guard<std::mutex> lock(m_ingress->mutex);
            const bool businessGroup = m_group != EntryGroup::kProbe;
            const auto index = static_cast<std::size_t>(m_group);
            m_granted = !m_ingress->stopping && (!businessGroup || m_ingress->counts[index] < options.maxConcurrency) &&
                        bytes <= m_limit - m_ingress->reservedBytes;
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
        bool Reserve(std::size_t bytes)
        {
            std::lock_guard<std::mutex> lock(m_ingress->mutex);
            if (m_ingress->stopping || bytes > m_limit - m_ingress->reservedBytes) {
                return false;
            }
            m_bytes += bytes;
            m_ingress->reservedBytes += bytes;
            return true;
        }

    private:
        std::shared_ptr<Ingress> m_ingress;
        EntryGroup m_group;
        std::size_t m_limit;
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
            if (m_limits.expectedLength) {
                m_body.reserve(*m_limits.expectedLength);
            }
        }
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
            if (length > m_limits.maxLength - m_body.size() ||
                (m_limits.expectedLength && length > *m_limits.expectedLength - m_body.size())) {
                Finish(Outcome::kFailed);
                return butil::Status(EFBIG, "HTTP 实际正文超过容量或声明长度");
            }
            if (!m_limits.expectedLength && !m_admission->Reserve(length)) {
                Finish(Outcome::kFailed);
                return butil::Status(ENOBUFS, "HTTP 共享正文预算不足");
            }
            try {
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
            m_readerEnded = true;
            if (m_outcome == Outcome::kReceiving) {
                if (Clock::now() >= m_limits.deadline) {
                    Finish(Outcome::kTimedOut);
                } else if (!status.ok() || (m_limits.expectedLength && m_body.size() != *m_limits.expectedLength)) {
                    Finish(Outcome::kFailed);
                } else {
                    Finish(Outcome::kComplete);
                }
            }
        }
        void Stop()
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            if (m_outcome == Outcome::kReceiving) {
                Finish(Outcome::kStopped);
            }
        }
        void Cancel()
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            if (m_outcome == Outcome::kReceiving) {
                Finish(Outcome::kFailed);
            }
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
            if (m_outcome != Outcome::kComplete || !m_readerEnded) {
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
        bool m_readerEnded = false;
    };

    class ReceiveCancelled final : public google::protobuf::Closure
    {
    public:
        explicit ReceiveCancelled(std::weak_ptr<ReceiveState> state)
            : m_state(std::move(state))
        {
        }
        void Run() override
        {
            if (auto state = m_state.lock()) {
                state->Cancel();
            }
            delete this;
        }

    private:
        std::weak_ptr<ReceiveState> m_state;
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

    struct Download : std::enable_shared_from_this<Download>
    {
        enum class SendDecision
        {
            kPending,
            kCommitted,
            kAbandoned
        };
        class Stopped final : public google::protobuf::Closure
        {
        public:
            explicit Stopped(std::weak_ptr<Download> task)
                : m_task(std::move(task))
            {
            }
            void Run() override
            {
                if (auto task = m_task.lock()) {
                    task->Cancel();
                }
                delete this;
            }

        private:
            std::weak_ptr<Download> m_task;
        };

        Download(Impl& ownerValue, std::unique_ptr<JobResultLease> leaseValue)
            : owner(ownerValue)
            , lease(std::move(leaseValue))
            , deadline(Clock::now() + owner.options.downloadTimeout)
        {
        }
        void Cancel()
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            cancelled = true;
            changed.notify_all();
        }
        void Expire(Clock::time_point now)
        {
            if (now >= deadline) {
                Cancel();
            }
        }
        bool Reapable()
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            return finished;
        }
        bool WaitPrepared()
        {
            std::unique_lock<bthread::Mutex> lock(mutex);
            changed.wait(lock, [this] { return prepared || cancelled; });
            if (!prepared || !firstReadSucceeded || cancelled) {
                return false;
            }
            // 响应准备已取得决定权；取消不能让线程先退出、再把 PA 交给已结束任务。
            headersClaimed = true;
            return true;
        }
        void Abandon()
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            if (decision == SendDecision::kPending) {
                decision = SendDecision::kAbandoned;
                changed.notify_all();
            }
        }
        bool Commit(butil::intrusive_ptr<brpc::ProgressiveAttachment> value)
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            if (finished || decision != SendDecision::kPending) {
                return false;
            }
            attachment = std::move(value);
            decision = SendDecision::kCommitted;
            changed.notify_all();
            return true;
        }
        bool ShouldStop()
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            return cancelled || Clock::now() >= deadline;
        }
        bool Transfer(butil::intrusive_ptr<brpc::ProgressiveAttachment>& output)
        {
            std::array<char, kDownloadChunkBytes> buffer{};
            std::size_t bytes = 0;
            std::size_t offset = 0;
            std::string error;
            bool succeeded = lease->Read(0, buffer.data(), buffer.size(), bytes, error);
            {
                std::unique_lock<bthread::Mutex> lock(mutex);
                firstReadSucceeded = succeeded;
                prepared = true;
                changed.notify_all();
                if (succeeded) {
                    changed.wait(lock, [this] {
                        return decision != SendDecision::kPending || (cancelled && !headersClaimed);
                    });
                    output = std::move(attachment);
                    succeeded = decision == SendDecision::kCommitted && !cancelled;
                }
            }
            while (succeeded && offset < lease->Size()) {
                if (ShouldStop() || bytes == 0) {
                    return false;
                }
                // 保留当前块；写队列拥塞时不能再次读文件或推进偏移。
                while (output->Write(buffer.data(), bytes) != 0) {
                    if (errno != brpc::EOVERCROWDED || ShouldStop()) {
                        return false;
                    }
                    std::unique_lock<bthread::Mutex> lock(mutex);
                    if (!cancelled) {
                        changed.wait_for(lock, 10000);
                    }
                }
                offset += bytes;
                if (offset < lease->Size()) {
                    succeeded = lease->Read(offset, buffer.data(), buffer.size(), bytes, error);
                }
            }
            return succeeded;
        }
        void Run() noexcept
        {
            bool succeeded = false;
            butil::intrusive_ptr<brpc::ProgressiveAttachment> output;
            try {
                succeeded = Transfer(output);
            } catch (...) {
                std::lock_guard<bthread::Mutex> lock(mutex);
                firstReadSucceeded = false;
                prepared = true;
                changed.notify_all();
            }
            if (!succeeded) {
                lease->MarkReadFailed();
            }
            // PA 在 done 后释放；中途错误可表现为短正文，客户端必须核对 DCP-Result-Size。
            output.reset();
            lease.reset();
            {
                std::lock_guard<bthread::Mutex> lock(mutex);
                finished = true;
            }
            owner.wakeup.notify_all();
        }

        Impl& owner;
        std::unique_ptr<JobResultLease> lease;
        Clock::time_point deadline;
        bthread::Mutex mutex;
        bthread::ConditionVariable changed;
        bool cancelled = false;
        bool prepared = false;
        bool firstReadSucceeded = false;
        bool headersClaimed = false;
        SendDecision decision = SendDecision::kPending;
        bool finished = false;
        butil::intrusive_ptr<brpc::ProgressiveAttachment> attachment;
        std::thread thread;
    };

    Impl(HttpServerOptions optionsValue, Handler handlerValue)
        : options(std::move(optionsValue))
        , handler(std::move(handlerValue))
        , ingress(std::make_shared<Ingress>())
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
        std::shared_ptr<Download> task;
        try {
            const auto& header = controller->http_request();
            request.method = brpc::HttpMethod2Str(header.method());
            request.path = header.uri().path();
            request.query = header.uri().query();
            auto route = ResolveHttpRoute(request.method, request.path);
            if (const auto* error = std::get_if<HttpRouteError>(&route)) {
                GatewayHttpResponse response;
                response.status = error->status;
                response.body = nlohmann::json{{"error", {{"code", error->code}, {"message", error->message}}}}.dump();
                if (!error->allow.empty()) {
                    response.headers.emplace_back("Allow", error->allow);
                }
                response.headers.emplace_back("Connection", "close");
                WriteResponse(*controller, std::move(response));
                return;
            }
            request.route = std::get<HttpRoute>(std::move(route));
            const auto group = GroupOf(request.route.action);
            for (auto entry = header.HeaderBegin(); entry != header.HeaderEnd(); ++entry) {
                request.headers.emplace_back(entry->first, entry->second);
            }
            const auto* contentEncoding = header.GetHeader("Content-Encoding");
            if (contentEncoding && Normalize(*contentEncoding) != "identity") {
                Reject(*controller, 415, "请求正文仅支持 identity 编码");
                return;
            }
            const bool isSubmit = request.route.action == HttpAction::kSubmitJob;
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
                const auto value = Normalize(*contentLength);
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
                if (Normalize(header.content_type()).empty()) {
                    Reject(*controller, 400, "提交缺少 Content-Type");
                    return;
                }
                request.inputEncoding = ParseEncoding(header.content_type());
                if (!request.inputEncoding) {
                    Reject(*controller, 415, "Content-Type 必须为单一受支持的正文类型");
                    return;
                }
                if (expectedLength && *expectedLength > options.payloadMaxLength) {
                    Reject(*controller, 413, "请求正文超过单请求容量");
                    return;
                }
            }
            admission = std::make_shared<Admission>(ingress, group, expectedLength.value_or(0), options);
            if (!admission->Granted()) {
                Reject(*controller, 503, "HTTP 正在停止或应用接纳容量已满");
                return;
            }
            const ReceiveLimits limits{isSubmit ? options.payloadMaxLength : 0, expectedLength, deadline};
            receive = std::make_shared<ReceiveState>(admission, limits);
            if (!RegisterReceive(receive)) {
                controller->CloseConnection("HTTP 已停止接收");
                return;
            }
            controller->request_will_be_read_progressively();
            // socket 失败时 Controller 仍保活 RPA，不能只等读取器析构通知接收结束。
            controller->NotifyOnCancel(new ReceiveCancelled(receive));
            // 安装可同步触发 OnEndOfMessage；读取器只记录状态，完成权仍在本回调。
            controller->ReadProgressiveAttachmentBy(new Reader(receive, ingress));
            if (!receive->Wait(request.body)) {
                controller->CloseConnection("HTTP 正文未完整接收、超过期限或已停止");
                return;
            }
            request.receivedAt = Clock::now();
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
            if (!response.result) {
                WriteResponse(*controller, std::move(response));
                return;
            }
            if (header.method() == brpc::HTTP_METHOD_HEAD) {
                response.headers.emplace_back("Content-Length", std::to_string(response.result->Size()));
                response.result.reset();
                response.body.clear();
                WriteResponse(*controller, std::move(response));
                return;
            }
            task = StartDownload(std::move(response.result));
            if (!task || !task->WaitPrepared()) {
                if (task) {
                    task->Abandon();
                }
                Reject(*controller, 500, "结果发送任务或首块读取失败");
                return;
            }
            WriteResponse(*controller, std::move(response));
            auto stopped = std::make_unique<Download::Stopped>(task);
            auto attachment = controller->CreateProgressiveAttachment(brpc::FORCE_STOP);
            attachment->NotifyOnStopped(stopped.release());
            // done 后发送线程才可写入；随后代码不再借用 Controller 或 Proto。
            // Server::Join 按 done 排空；完成之前必须结束回调对 Impl 的最后借用。
            request = GatewayHttpRequest{};
            receive.reset();
            admission.reset();
            auto* finish = completion.release();
            controller = nullptr;
            finish->Run();
            if (!task->Commit(std::move(attachment))) {
                task->Abandon();
            }
        } catch (...) {
            if (task) {
                task->Abandon();
            }
            if (controller) {
                Reject(*controller, 500, "HTTP 业务处理异常");
            }
        }
    }

    std::shared_ptr<Download> StartDownload(std::unique_ptr<JobResultLease> lease)
    {
        auto task = std::make_shared<Download>(*this, std::move(lease));
        std::lock_guard<std::mutex> lock(mutex);
        if (stopping) {
            return {};
        }
        downloads.push_back(task);
        try {
            task->thread = std::thread([task] { task->Run(); });
        } catch (...) {
            downloads.pop_back();
            return {};
        }
        return task;
    }

    void Maintain()
    {
        for (;;) {
            std::vector<std::shared_ptr<Download>> completed;
            {
                std::unique_lock<std::mutex> lock(mutex);
                const auto now = Clock::now();
                auto download = downloads.begin();
                while (download != downloads.end()) {
                    (*download)->Expire(now);
                    if ((*download)->Reapable()) {
                        completed.push_back(*download);
                        download = downloads.erase(download);
                    } else {
                        ++download;
                    }
                }
                if (completed.empty()) {
                    if (stopping && downloads.empty()) {
                        return;
                    }
                    wakeup.wait_for(lock, std::chrono::milliseconds(10));
                }
            }
            // join 在注册锁外进行；结束任务立即回收，不积存至停机。
            for (const auto& download : completed) {
                download->thread.join();
            }
        }
    }

    HttpServerOptions options;
    Handler handler;
    std::shared_ptr<Ingress> ingress;
    std::mutex lifecycle;
    std::mutex joinMutex;
    std::mutex mutex;
    std::condition_variable wakeup;
    std::vector<std::weak_ptr<ReceiveState>> receivers;
    std::vector<std::shared_ptr<Download>> downloads;
    std::thread maintenance;
    std::atomic<bool> ready{true};
    bool started = false;
    bool closed = false;
    bool stopping = false;
    // Server 析构早于其借用的适配器；维护线程已在外层析构中排空。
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
    try {
        m_impl->maintenance = std::thread([this] { m_impl->Maintain(); });
    } catch (...) {
        return false;
    }
    const auto endpoint = m_impl->options.listenAddress + ":" + std::to_string(port);
    if (m_impl->server.Start(endpoint.c_str(), &options) != 0) {
        {
            std::lock_guard<std::mutex> stateLock(m_impl->mutex);
            m_impl->stopping = true;
            m_impl->wakeup.notify_all();
        }
        m_impl->maintenance.join();
        m_impl->stopping = false;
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
    std::vector<std::shared_ptr<Impl::Download>> downloads;
    {
        std::lock_guard<std::mutex> stateLock(m_impl->mutex);
        m_impl->stopping = true;
        for (const auto& weak : m_impl->receivers) {
            if (auto receiver = weak.lock()) {
                receivers.push_back(std::move(receiver));
            }
        }
        downloads = m_impl->downloads;
        m_impl->wakeup.notify_all();
    }
    // 不在登记锁内进入接收或下载状态锁，避免与回调资源归还形成锁环。
    for (const auto& receiver : receivers) {
        receiver->Stop();
    }
    for (const auto& download : downloads) {
        download->Cancel();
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
    if (m_impl->maintenance.joinable()) {
        m_impl->maintenance.join();
    }
}
}  // namespace dcp

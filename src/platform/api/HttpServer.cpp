/**
 * @file HttpServer.cpp
 * @brief Master 北向 cpp-httplib 监听封装实现
 */

#include "HttpServer.h"

#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <ctime>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include <httplib.h>

#include "infra/log/Log.h"

namespace dcp {
namespace {

/**
 * @brief 校验监听与资源上限配置
 * @throws std::invalid_argument 任一上限为 0 时；0 在 cpp-httplib 中意味着“不限制”，
 *   会使待处理队列与停机排空时延无界，因此不得静默接受
 */
HttpServerOptions ValidateOptions(HttpServerOptions options)
{
    if (options.workerThreads <= 0) {
        throw std::invalid_argument("北向 HTTP 线程数必须大于 0");
    }
    if (options.listenAddress.empty()) {
        throw std::invalid_argument("北向 HTTP 监听地址不得为空");
    }
    if (options.maxQueuedRequests == 0) {
        throw std::invalid_argument("北向 HTTP 待处理请求上限必须大于 0（0 在 cpp-httplib 中表示不限制）");
    }
    if (options.maxBufferedPayloadSize < options.payloadMaxLength) {
        throw std::invalid_argument("北向 HTTP 总读取字节预算不得小于单请求上限");
    }
    if (options.payloadMaxLength == 0) {
        throw std::invalid_argument("北向 HTTP 请求体上限必须大于 0");
    }
    if (options.listenReadyTimeout.count() <= 0) {
        throw std::invalid_argument("北向 HTTP 监听就绪期限必须为正数");
    }
    return options;
}

/** @brief httplib 的 stop 只处理已运行状态；补足已绑定但线程未进入监听的资源合同。 */
class BoundServer final : public httplib::Server
{
public:
    ~BoundServer() override { CancelBinding(); }
    void CancelBinding() noexcept
    {
        decommission();
        const auto socket = svr_sock_.exchange(INVALID_SOCKET);
        if (socket != INVALID_SOCKET) {
            httplib::detail::shutdown_socket(socket);
            httplib::detail::close_socket(socket);
        }
    }
};
}  // namespace

struct HttpServer::Impl
{
    explicit Impl(HttpServerOptions options, ListenThreadFactory threadFactory)
        : m_options(ValidateOptions(std::move(options)))
        , m_threadFactory(std::move(threadFactory))
    {
        if (!m_threadFactory) {
            m_threadFactory = [](std::function<void()> routine) { return std::thread(std::move(routine)); };
        }
    }

    enum class State
    {
        kNew,
        kRunning,
        kClosed,
    };

    mutable std::mutex m_lifecycleMutex;
    State m_state = State::kNew;
    HttpServerOptions m_options;
    ListenThreadFactory m_threadFactory;
    BoundServer m_server;
    std::atomic<bool> m_ready{true};
    std::mutex m_startMutex;
    std::condition_variable m_startCondition;
    bool m_listening = false;
    bool m_cancelled = false;
    std::thread m_listenThread;
    std::mutex m_bodyMutex;
    std::size_t m_bufferedSize = 0;
};

namespace {

/** @brief 与原 brpc ServerOptions.idle_timeout_sec=60 等价的连接空闲/读写超时（秒） */
constexpr time_t kIdleTimeoutSec = 60;

}  // namespace

HttpServer::HttpServer(int workerThreads)
    : HttpServer(HttpServerOptions{workerThreads})
{
}

HttpServer::HttpServer(HttpServerOptions options, ListenThreadFactory threadFactory)
    : m_impl(std::make_unique<Impl>(std::move(options), std::move(threadFactory)))
{
    // 元数据处理和结果下载共享有限线程池；显式配置容量，避免随硬件核心数隐式改变。
    const auto threadCount = static_cast<std::size_t>(m_impl->m_options.workerThreads);
    // ThreadPool(n, max_n, mqr)：max_n = n 禁用动态扩线程，使并发度可预测；
    // mqr > 0 才有待处理队列上限（默认 0 不限制，会使 Join 排空无界）
    const auto maxQueuedRequests = m_impl->m_options.maxQueuedRequests;
    m_impl->m_server.new_task_queue = [threadCount, maxQueuedRequests]() {
        return new httplib::ThreadPool(threadCount, threadCount, maxQueuedRequests);
    };

    // httplib 默认请求体上限为 100 MiB，不是本项目的内存预算；改为显式配置值，
    // 使超大载荷在读取阶段就被拒绝，不进入业务处理
    m_impl->m_server.set_payload_max_length(m_impl->m_options.payloadMaxLength);

    // httplib 默认开启 SO_REUSEPORT，会允许两个进程绑定同一端口；改回与原 brpc 一致的
    // SO_REUSEADDR，保证端口被占用时 Start 立即失败
    m_impl->m_server.set_socket_options([](socket_t socket) {
        httplib::set_socket_opt(socket, SOL_SOCKET, SO_REUSEADDR, 1);
    });

    // 等价于原 brpc ServerOptions.idle_timeout_sec=60 的 keep-alive 与读写超时
    m_impl->m_server.set_keep_alive_timeout(kIdleTimeoutSec);
    m_impl->m_server.set_read_timeout(kIdleTimeoutSec, 0);
    m_impl->m_server.set_write_timeout(kIdleTimeoutSec, 0);

    m_impl->m_server.set_pre_request_handler([](const httplib::Request& request, httplib::Response& response) {
        if (request.method == "GET" || request.method == "HEAD" || request.method == "OPTIONS") {
            std::size_t length = 0;
            const auto text = request.get_header_value("Content-Length");
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), length);
            if (request.has_header("Transfer-Encoding") ||
                (!text.empty() && (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || length != 0)
                )) {
                response.status = 400;
                response.set_header("Connection", "close");
                return httplib::Server::HandlerResponse::Handled;
            }
        }
        return httplib::Server::HandlerResponse::Unhandled;
    });

    // /status 就绪探针：替代原 brpc 内建页面，test/scripts 与 docker 部署脚本以 curl -f 轮询它
    m_impl->m_server.Get("/status", [this](const httplib::Request&, httplib::Response& response) {
        const bool ready = m_impl->m_ready.load(std::memory_order_acquire);
        response.status = ready ? 200 : 503;
        response.set_content(ready ? "ok" : "未就绪", "text/plain");
    });
}

HttpServer::~HttpServer()
{
    Stop();
    Join();
}

void HttpServer::HandlePost(const std::string& pattern, StreamingHandler handler)
{
    HandleBodyMethods(pattern, std::move(handler), true);
}

void HttpServer::HandleBodyMethods(const std::string& pattern, StreamingHandler handler, bool postOnly)
{
    const httplib::Server::HandlerWithContentReader stream = [this, handler = std::move(handler)](
                                                                 const httplib::Request& request,
                                                                 httplib::Response& response,
                                                                 const httplib::ContentReader& contentReader
                                                             ) {
        struct Permit
        {
            Impl& owner;
            std::size_t size = 0;  ///< 本请求占用的缓冲容量，单位字节。
            ~Permit()
            {
                std::lock_guard<std::mutex> lock(owner.m_bodyMutex);
                owner.m_bufferedSize -= size;
            }
        } permit{*m_impl};
        bool consumed = false;
        const BodyReader reader = [&]() -> std::optional<std::string> {
            if (consumed) {
                throw std::logic_error("HTTP 请求体只能读取一次");
            }
            consumed = true;
            if (request.has_header("Content-Encoding") && request.get_header_value("Content-Encoding") != "identity") {
                response.status = 415;
                response.set_content("请求体不支持压缩编码", "text/plain");
                return std::nullopt;
            }
            std::size_t bytes = m_impl->m_options.payloadMaxLength;
            if (request.has_header("Content-Length")) {
                const auto text = request.get_header_value("Content-Length");
                const auto parsed = std::from_chars(text.data(), text.data() + text.size(), bytes);
                if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
                    response.status = 400;
                    return std::nullopt;
                }
            } else if (!request.has_header("Transfer-Encoding")) {
                bytes = 0;
            }
            if (bytes > m_impl->m_options.payloadMaxLength) {
                response.status = 413;
                return std::nullopt;
            }
            {
                std::lock_guard<std::mutex> lock(m_impl->m_bodyMutex);
                if (bytes > m_impl->m_options.maxBufferedPayloadSize - m_impl->m_bufferedSize) {
                    response.status = 503;
                    response.set_content("HTTP 请求体总字节预算已满", "text/plain");
                    return std::nullopt;
                }
                m_impl->m_bufferedSize += bytes;
                permit.size = bytes;
            }
            std::string body;
            body.reserve(bytes);
            bool oversized = false;
            if (!contentReader([&](const char* data, std::size_t length) {
                    if (length > bytes - body.size()) {
                        oversized = true;
                        return false;
                    }
                    body.append(data, length);
                    return true;
                })) {
                response.status = oversized ? 413 : (response.status == 413 ? 413 : 400);
                return std::nullopt;
            }
            return body;
        };
        handler(request, response, reader);
        // 前置拒绝或读取失败时关闭连接，不把未读 body 当作下一条 keep-alive 请求。
        if (!consumed || response.status >= 400) {
            response.set_header("Connection", "close");
        }
    };
    m_impl->m_server.Post(pattern, stream);
    if (!postOnly) {
        m_impl->m_server.Put(pattern, stream);
        m_impl->m_server.Delete(pattern, stream);
        m_impl->m_server.Patch(pattern, stream);
    }
}

void HttpServer::HandleAllMethods(const std::string& pattern, Handler handler)
{
    m_impl->m_server.Get(pattern, handler);
    m_impl->m_server.Options(pattern, handler);
    // 所有可携带请求体的方法共享流式读取预算；兼容现有只读 Request 处理器。
    const auto buffered =
        [handler](const httplib::Request& request, httplib::Response& response, const BodyReader& reader) {
            auto body = reader();
            if (!body) {
                return;
            }
            auto input = request;
            input.body = std::move(*body);
            handler(input, response);
        };
    HandleBodyMethods(pattern, buffered, false);
}

bool HttpServer::Start(int port)
{
    std::lock_guard<std::mutex> lock(m_impl->m_lifecycleMutex);
    if (m_impl->m_state != Impl::State::kNew) {
        ERRLOG("北向 HTTP server 禁止重复 Start（Start-Stop-Start 不被支持）");
        return false;
    }
    if (!m_impl->m_server.is_valid()) {
        ERRLOG("北向 HTTP server 初始化无效");
        return false;
    }
    // 先同步绑定端口，端口占用等错误可立即返回 false
    if (!m_impl->m_server.bind_to_port(m_impl->m_options.listenAddress, port)) {
        ERRLOG("北向 HTTP 端口绑定失败：%s:%d", m_impl->m_options.listenAddress.c_str(), port);
        return false;
    }

    try {
        m_impl->m_listenThread = m_impl->m_threadFactory([this]() {
            // 从进入监听到 start_handler 的短握手持同一把锁；迟到线程会看到取消标记。
            std::unique_lock<std::mutex> startLock(m_impl->m_startMutex);
            if (m_impl->m_cancelled) {
                return;
            }
            m_impl->m_server.set_start_handler([this, &startLock] {
                m_impl->m_listening = true;
                startLock.unlock();
                m_impl->m_startCondition.notify_all();
            });
            m_impl->m_server.listen_after_bind();
        });
    } catch (const std::exception& error) {
        ERRLOG("北向 HTTP 监听线程创建失败：%s", error.what());
        m_impl->m_server.CancelBinding();
        m_impl->m_state = Impl::State::kClosed;
        return false;
    }
    std::unique_lock<std::mutex> startLock(m_impl->m_startMutex);
    if (!m_impl->m_startCondition.wait_for(startLock, m_impl->m_options.listenReadyTimeout, [this] {
            return m_impl->m_listening;
        })) {
        ERRLOG("北向 HTTP 监听线程启动超时");
        m_impl->m_cancelled = true;
        startLock.unlock();
        m_impl->m_listenThread.join();
        m_impl->m_server.CancelBinding();
        m_impl->m_state = Impl::State::kClosed;
        return false;
    }

    m_impl->m_state = Impl::State::kRunning;
    return true;
}

void HttpServer::SetReady(bool ready)
{
    m_impl->m_ready.store(ready, std::memory_order_release);
}

void HttpServer::Stop()
{
    std::lock_guard<std::mutex> lock(m_impl->m_lifecycleMutex);
    m_impl->m_ready.store(false, std::memory_order_release);
    if (m_impl->m_state == Impl::State::kRunning) {
        m_impl->m_server.CancelBinding();
    }
    m_impl->m_state = Impl::State::kClosed;
}

void HttpServer::Join()
{
    std::thread listenThread;
    {
        std::lock_guard<std::mutex> lock(m_impl->m_lifecycleMutex);
        listenThread = std::move(m_impl->m_listenThread);
    }
    if (listenThread.joinable()) {
        listenThread.join();
    }
}

}  // namespace dcp

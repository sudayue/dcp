/**
 * @file HttpServer.cpp
 * @brief Master 北向 cpp-httplib 监听封装实现
 */

#include "HttpServer.h"

#include <cstddef>
#include <stdexcept>
#include <chrono>
#include <ctime>
#include <utility>

#include <mutex>
#include <thread>
#include <httplib.h>

#include "Log/Log.h"

namespace dcp {
struct HttpServer::Impl
{
    explicit Impl(int workerThreads)
        : m_workerThreads(workerThreads > 0 ? workerThreads : throw std::invalid_argument("北向 HTTP 线程数必须大于 0"))
    {
    }
    enum class State
    {
        kNew,
        kRunning,
        kClosed,
    };

    mutable std::mutex m_lifecycleMutex;
    State m_state = State::kNew;
    int m_workerThreads;
    httplib::Server m_server;
    std::thread m_listenThread;
};

namespace {

/** @brief 与原 brpc ServerOptions.idle_timeout_sec=60 等价的连接空闲/读写超时（秒） */
constexpr time_t kIdleTimeoutSec = 60;

/** @brief 等待监听线程进入 accept 循环的最长时间 */
constexpr auto kListenReadyTimeout = std::chrono::seconds(5);

}  // namespace

HttpServer::HttpServer(int workerThreads) : m_impl(std::make_unique<Impl>(workerThreads))
{
    // httplib 默认池为 max(8, 硬件核数-1)，且默认读写超时不约束 handler 执行时长：
    // 慢 Worker 计算会让线程挂满 channel 超时，故线程池大小必须显式配置
    const auto threadCount = static_cast<std::size_t>(m_impl->m_workerThreads);
    m_impl->m_server.new_task_queue = [threadCount]() { return new httplib::ThreadPool(threadCount); };

    // httplib 默认开启 SO_REUSEPORT，会允许两个进程绑定同一端口；改回与原 brpc 一致的
    // SO_REUSEADDR，保证端口被占用时 Start 立即失败
    m_impl->m_server.set_socket_options(
        [](socket_t socket) { httplib::set_socket_opt(socket, SOL_SOCKET, SO_REUSEADDR, 1); });

    // 等价于原 brpc ServerOptions.idle_timeout_sec=60 的 keep-alive 与读写超时
    m_impl->m_server.set_keep_alive_timeout(kIdleTimeoutSec);
    m_impl->m_server.set_read_timeout(kIdleTimeoutSec, 0);
    m_impl->m_server.set_write_timeout(kIdleTimeoutSec, 0);

    // /status 就绪探针：替代原 brpc 内建页面，test/scripts 与 docker 部署脚本以 curl -f 轮询它
    m_impl->m_server.Get("/status", [](const httplib::Request&, httplib::Response& response) {
        response.status = 200;
        response.set_content("ok", "text/plain");
    });
}

HttpServer::~HttpServer()
{
    Stop();
    Join();
}

void HttpServer::HandleAllMethods(const std::string& pattern, Handler handler)
{
    m_impl->m_server.Get(pattern, handler);
    m_impl->m_server.Post(pattern, handler);
    m_impl->m_server.Put(pattern, handler);
    m_impl->m_server.Delete(pattern, handler);
    m_impl->m_server.Patch(pattern, handler);
    m_impl->m_server.Options(pattern, handler);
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
    if (!m_impl->m_server.bind_to_port("0.0.0.0", port)) {
        ERRLOG("北向 HTTP 端口绑定失败：%d", port);
        return false;
    }

    m_impl->m_listenThread = std::thread([this]() { m_impl->m_server.listen_after_bind(); });
    // 等待监听线程进入 accept 循环，保证之后 Stop 的 close 能唤醒 accept，Join 不会挂死
    const auto deadline = std::chrono::steady_clock::now() + kListenReadyTimeout;
    while (!m_impl->m_server.is_running() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!m_impl->m_server.is_running()) {
        ERRLOG("北向 HTTP 监听线程启动超时");
        if (m_impl->m_listenThread.joinable()) {
            m_impl->m_listenThread.join();
        }
        m_impl->m_state = Impl::State::kClosed;
        return false;
    }

    m_impl->m_state = Impl::State::kRunning;
    return true;
}

void HttpServer::Stop()
{
    std::lock_guard<std::mutex> lock(m_impl->m_lifecycleMutex);
    if (m_impl->m_state == Impl::State::kRunning) {
        m_impl->m_server.stop();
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

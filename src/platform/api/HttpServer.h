/**
 * @file HttpServer.h
 * @brief Master 北向 cpp-httplib 监听封装
 *
 * 将 cpp-httplib 的阻塞式 listen 封装为 Start/Stop/Join 生命周期，
 * 并内建 /status 就绪探针（替代原 brpc 内建页面，供部署脚本与 E2E 等待就绪）。
 */

#ifndef DCP_PLATFORM_API_HTTP_SERVER_H
#define DCP_PLATFORM_API_HTTP_SERVER_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include "HttpServerOptions.h"

namespace httplib {
struct Request;
struct Response;
}  // namespace httplib

namespace dcp {

/**
 * @class HttpServer
 * @brief cpp-httplib 服务端生命周期封装
 *
 * 状态机：kNew → kRunning → kClosed。
 * - Start 仅允许从未启动的 kNew 状态调用；端口绑定失败可重试，监听线程创建或握手失败进入 kClosed；
 * - Stop 后实例进入终态 kClosed，禁止再次 Start（不通过重建空 Server 恢复可启动状态）；
 * - 析构自动 Stop + Join。
 */
class HttpServer
{
public:
    /** @brief 请求体读取器，仅在当前同步处理器调用期间有效，不得保存或交给异步任务。 */
    using BodyReader = std::function<std::optional<std::string>()>;
    using StreamingHandler = std::function<void(const httplib::Request&, httplib::Response&, const BodyReader&)>;
    using Handler = std::function<void(const httplib::Request&, httplib::Response&)>;
    /** @brief 及时返回执行例程恰好一次的可 join 线程；空值使用标准线程，供可控启动验证。 */
    using ListenThreadFactory = std::function<std::thread(std::function<void()>)>;

    /**
     * @brief 构造北向 HTTP 服务（仅指定线程数，其余取默认上限）
     * @param workerThreads 有限请求线程数，需覆盖元数据处理与同时下载。
     */
    explicit HttpServer(int workerThreads);

    /**
     * @brief 构造北向 HTTP 服务（完整配置）
     * @param options 线程数、监听地址与资源上限
     * @param threadFactory 监听线程创建方式；须遵守 ListenThreadFactory 的完成及所有权合同
     * @throws std::invalid_argument 当线程数非正、监听地址为空或任一上限为 0 时
     */
    explicit HttpServer(HttpServerOptions options, ListenThreadFactory threadFactory = {});

    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    /**
     * @brief 注册对所有常见 HTTP 方法生效的正则路由
     * @param pattern httplib 正则（如 R"(/api/dcp/v4/.*)"）；httplib 会将 HEAD 分发到 GET 路由
     * @param handler 请求处理器
     * @note 必须在 Start 之前调用；/status 探针先于业务路由注册，优先匹配
     */
    void HandleAllMethods(const std::string& pattern, Handler handler);
    /** @brief 在读取请求体前同步处理元数据，BodyReader 仅能在本次调用中读取一次并受共享预算保护。 */
    void HandlePost(const std::string& pattern, StreamingHandler handler);

    /**
     * @brief 绑定端口并启动监听线程
     * @param port 监听端口；绑定地址由构造时的 HttpServerOptions::listenAddress 决定
     * @return 绑定及监听握手成功返回 true；端口占用、非 kNew 状态、线程创建或握手失败返回 false
     */
    bool Start(int port);

    /** @brief 发布正式组件就绪状态，/status 在未就绪时返回 503。 */
    void SetReady(bool ready);

    /** @brief 停止接受新连接并退出监听循环；幂等，Stop 后实例不可再启动 */
    void Stop();

    /**
     * @brief 等待监听线程退出；应在 Stop 之后调用，幂等
     *
     * @note 本调用会等待**已排队的全部请求**处理完成：cpp-httplib 的 `Server::stop()`
     *   只关闭监听 socket，`listen_internal()` 随后调用 `task_queue->shutdown()`，而
     *   `ThreadPool::worker` 仅在「已置停止标志且队列为空」时退出。库未提供丢弃已排队
     *   任务的接口，因此停机时延只能由 `maxQueuedRequests` 前置约束，上界见
     *   HttpServerOptions 的注释。
     */
    void Join();

private:
    void HandleBodyMethods(const std::string& pattern, StreamingHandler handler, bool postOnly);
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_API_HTTP_SERVER_H

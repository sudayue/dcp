/**
 * @file HttpServer.h
 * @brief Master 北向 cpp-httplib 监听封装
 *
 * 将 cpp-httplib 的阻塞式 listen 封装为 Start/Stop/Join 生命周期，
 * 并内建 /status 就绪探针（替代原 brpc 内建页面，供部署脚本与 E2E 等待就绪）。
 */

#ifndef DCP_MASTER_HTTP_HTTP_SERVER_H
#define DCP_MASTER_HTTP_HTTP_SERVER_H

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

namespace httplib {
struct Request;
struct Response;
}  // namespace httplib

namespace dcp {

/**
 * @brief 北向 HTTP 监听与资源上限配置
 *
 * 两项上限共同约束停机排空时延：cpp-httplib 的 `ThreadPool::shutdown()` 只置停止标志，
 * 工作线程仍会先排空已排队任务再退出，且未提供丢弃已排队任务的接口。因此 `Join()`
 * 的最坏时延只能由队列上限前置收敛：
 *
 *     Join() 最坏时延 ≈ maxQueuedRequests / workerThreads × 单请求最坏时延
 *
 * 单请求最坏时延由同步 calculate 的 `channel.timeout_ms` 决定（默认 120s）。
 */
struct HttpServerOptions
{
    /// 请求处理线程池大小，必须大于 0。同步 handler 最长可占用线程达上游 RPC 超时
    /// （如 Master 的 channel.timeout_ms，默认 120s），池须显著大于同步在途上限，
    /// 为 /status 探针与短请求保留余量
    int workerThreads = 32;
    /// 监听地址；默认绑定全部网卡，隔离部署建议 127.0.0.1 配合反向代理/防火墙
    std::string listenAddress = "0.0.0.0";
    /// 待处理请求上限；必须大于 0（cpp-httplib 中 0 表示不限制，会使 Join 排空无界）
    std::size_t maxQueuedRequests = 256;
    /// 单请求体字节上限；必须大于 0（cpp-httplib 默认 100 MiB，不是本项目的内存预算）
    std::size_t payloadMaxLength = 16 * 1024 * 1024;
};

/**
 * @class HttpServer
 * @brief cpp-httplib 服务端生命周期封装
 *
 * 状态机：kNew → kRunning → kClosed。
 * - Start 仅允许从未启动的 kNew 状态调用一次，绑定失败返回 false；
 * - Stop 后实例进入终态 kClosed，禁止再次 Start（不通过重建空 Server 恢复可启动状态）；
 * - 析构自动 Stop + Join。
 */
class HttpServer
{
public:
    /** @brief 请求处理器：读取请求、填写响应 */
    using Handler = std::function<void(const httplib::Request&, httplib::Response&)>;

    /**
     * @brief 构造北向 HTTP 服务（仅指定线程数，其余取默认上限）
     * @param workerThreads 请求处理线程池大小；同步 calculate 的 handler 最长占用线程
     *   channel.timeout_ms（默认 120s），池过小会被少量慢请求占满，拖垮 /status 探针与短请求
     */
    explicit HttpServer(int workerThreads);

    /**
     * @brief 构造北向 HTTP 服务（完整配置）
     * @param options 线程数、监听地址与资源上限
     * @throws std::invalid_argument 当线程数非正、监听地址为空或任一上限为 0 时
     */
    explicit HttpServer(HttpServerOptions options);

    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    /**
     * @brief 注册对所有常见 HTTP 方法生效的正则路由
     * @param pattern httplib 正则（如 R"(/api/dcp/v1/.*)"）；httplib 会将 HEAD 分发到 GET 路由
     * @param handler 请求处理器
     * @note 必须在 Start 之前调用；/status 探针先于业务路由注册，优先匹配
     */
    void HandleAllMethods(const std::string& pattern, Handler handler);

    /**
     * @brief 绑定端口并启动监听线程
     * @param port 监听端口；绑定地址由构造时的 HttpServerOptions::listenAddress 决定
     * @return 绑定成功返回 true；端口占用、重复 Start 或监听线程启动超时返回 false
     */
    bool Start(int port);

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
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_MASTER_HTTP_HTTP_SERVER_H

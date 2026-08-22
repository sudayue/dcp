/**
 * @file HttpServer.h
 * @brief Master 北向 cpp-httplib 监听封装
 *
 * 将 cpp-httplib 的阻塞式 listen 封装为 Start/Stop/Join 生命周期，
 * 并内建 /status 就绪探针（替代原 brpc 内建页面，供部署脚本与 E2E 等待就绪）。
 */

#ifndef DCP_MASTER_HTTP_HTTP_SERVER_H
#define DCP_MASTER_HTTP_HTTP_SERVER_H

#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include <httplib.h>

namespace dcp {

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
     * @brief 构造北向 HTTP 服务
     * @param workerThreads 请求处理线程池大小；同步 calculate 的 handler 最长占用线程
     *   channel.timeout_ms（默认 120s），池过小会被少量慢请求占满，拖垮 /status 探针与短请求
     */
    explicit HttpServer(int workerThreads);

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
     * @param port 监听端口（绑定 0.0.0.0）
     * @return 绑定成功返回 true；端口占用、重复 Start 或监听线程启动超时返回 false
     */
    bool Start(int port);

    /** @brief 停止接受新连接并退出监听循环；幂等，Stop 后实例不可再启动 */
    void Stop();

    /** @brief 等待监听线程退出；应在 Stop 之后调用，幂等 */
    void Join();

private:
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

}  // namespace dcp

#endif  // DCP_MASTER_HTTP_HTTP_SERVER_H

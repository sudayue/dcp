/** @brief 独立 brpc 北向 HTTP 服务，管理头阶段准入、渐进接收及结果发送的真实生命周期。 */
#ifndef DCP_PLATFORM_API_HTTP_SERVER_H
#define DCP_PLATFORM_API_HTTP_SERVER_H

#include <functional>
#include <memory>

#include "HttpServerOptions.h"
#include "HttpTypes.h"

namespace dcp {
class HttpServer final
{
public:
    using Handler = std::function<GatewayHttpResponse(GatewayHttpRequest)>;
    /** @brief 借用业务处理能力直到 Join；没有处理器时业务请求返回 404。 */
    explicit HttpServer(HttpServerOptions options = {}, Handler handler = {});
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;
    /** @brief 同步绑定并启动；绑定失败可以重试，Stop 后实例不可复用。 */
    bool Start(int port);
    /** @brief 更新 /status；未就绪时返回 503。 */
    void SetReady(bool ready);
    /** @brief 关闭应用准入、通知未完成接收和发送任务停止，再停止原生 Server；不取消已接纳 Job，幂等。 */
    void Stop();
    /** @brief Stop 后排空原生请求、接收读取器和实际发送尾部；不得从业务回调调用。 */
    void Join();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp
#endif  // DCP_PLATFORM_API_HTTP_SERVER_H

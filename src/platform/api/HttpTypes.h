#ifndef DCP_PLATFORM_API_HTTP_TYPES_H
#define DCP_PLATFORM_API_HTTP_TYPES_H

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "HttpRoute.h"
#include "contracts/PluginContract.h"
#include "infra/memory/MemoryBudget.h"
#include "infra/payload/Payload.h"

namespace dcp {

/** @brief 已接管的 HTTP 请求；路由及编码由 HTTP 边界解析，正文独占所有权，业务入口显式记录单调时间。 */
struct GatewayHttpRequest
{
    // 正文销毁后才归还统一预算；交付 Job 时随正文移动。
    memory::MemoryLease inputMemory;
    HttpRoute route;
    std::string body;
    /// 仅提交入口有编码；非提交请求不携带正文。
    std::optional<execution_contract::PayloadEncoding> inputEncoding;
    std::chrono::steady_clock::time_point receivedAt;
    /// 拥有请求停止检查能力；完整接收后的断连和 HTTP Stop 也会置位，借用不越过 HTTP 回调。
    std::function<bool()> stopRequested;
    /// 正文移入 Job 或接纳失败后归还 HTTP 字节预留；入口许可仍覆盖同步等待。
    std::function<void()> inputTransferred;
};

/** @brief 只在已接纳调用的错误正文使用的内部关联信息，不生成业务响应头。 */
struct HttpInvocationContext
{
    std::string jobId;
    std::string requestId;
};

/** @brief 拥有型响应；完整内存结果及其预算由 HTTP IOBuf 保留到真实发送尾部。 */
struct GatewayHttpResponse
{
    int status = 200;
    std::string contentType = "application/json";
    // 普通正文与目录构造预算也保留到发送尾部；正文先于租约析构。
    memory::MemoryLease bodyMemory;
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
    std::unique_ptr<payload::Payload> result;
    std::optional<HttpInvocationContext> invocation;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_API_HTTP_TYPES_H

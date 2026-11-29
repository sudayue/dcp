#ifndef DCP_PLATFORM_API_HTTP_TYPES_H
#define DCP_PLATFORM_API_HTTP_TYPES_H

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "HttpRoute.h"
#include "contracts/PluginContract.h"
#include "job/JobResult.h"

namespace dcp {
/** @brief 已接管的 HTTP 请求；路由及编码由 HTTP 边界解析，正文独占所有权，业务入口显式记录单调时间。 */
struct GatewayHttpRequest
{
    HttpRoute route;
    std::string body;
    /// 仅提交入口有编码；非提交请求不携带正文。
    std::optional<execution_contract::PayloadEncoding> inputEncoding;
    PayloadEncoding requestedOutputEncoding = PayloadEncoding::kUnspecified;
    std::chrono::steady_clock::time_point receivedAt;
    /// 拥有请求停止检查能力；完整接收后的断连和 HTTP Stop 也会置位，借用不越过 HTTP 回调。
    std::function<bool()> stopRequested;
    /// 正文移入 Job 或接纳失败后归还 HTTP 字节预留；入口许可仍覆盖同步等待。
    std::function<void()> inputTransferred;
};

/** @brief 只用于发送失败日志的内部关联信息，不写入响应正文或响应头。 */
struct HttpInvocationContext
{
    std::string jobId;
    std::string requestId;
};

/** @brief 拥有型响应；完整内存结果由 HTTP IOBuf 保留到真实发送尾部。 */
struct HttpSendSnapshot
{
    std::size_t bufferedBytes = 0;
    std::size_t activeSenders = 0;
};
struct GatewayHttpResponse
{
    int status = 200;
    std::string contentType = "application/json";
    std::variant<std::string, JobResult> body;
    std::vector<std::pair<std::string, std::string>> headers;
    std::optional<HttpInvocationContext> invocation;
};

/** @brief 解析已归一化（小写、去首尾空白）的单一 HTTP 媒体类型；不支持或未知返回空。 */
std::optional<execution_contract::PayloadEncoding> ParseHttpPayloadEncoding(std::string_view normalized) noexcept;
/** @brief 将正式结果载荷编码映射为唯一 HTTP Content-Type；未指定或未知抛 std::logic_error。 */
std::string_view HttpContentType(execution_contract::PayloadEncoding encoding);
}  // namespace dcp

#endif  // DCP_PLATFORM_API_HTTP_TYPES_H

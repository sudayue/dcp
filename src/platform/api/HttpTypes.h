#ifndef DCP_PLATFORM_API_HTTP_TYPES_H
#define DCP_PLATFORM_API_HTTP_TYPES_H

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "HttpRoute.h"
#include "contracts/ExecutionContract.h"
#include "job/JobResultStore.h"

namespace dcp {

/** @brief 已接管的 HTTP 请求；路由及编码由 HTTP 边界解析，正文独占所有权，业务入口显式记录单调时间。 */
struct GatewayHttpRequest
{
    HttpRoute route;
    std::string method;
    std::string path;
    std::string query;
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
    /// 仅提交入口有编码；非提交请求不携带正文。
    std::optional<execution_contract::PayloadEncoding> inputEncoding;
    std::chrono::steady_clock::time_point receivedAt;
};

/** @brief 拥有型响应；结果租约交给 HTTP 发送任务，覆盖文件读取和发送任务使用期。 */
struct GatewayHttpResponse
{
    int status = 200;
    std::string contentType = "application/json";
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
    std::unique_ptr<JobResultLease> result;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_API_HTTP_TYPES_H

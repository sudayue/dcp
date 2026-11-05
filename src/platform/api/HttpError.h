/** @brief 北向 HTTP 的稳定整数错误码与最小失败响应合同。 */
#ifndef DCP_PLATFORM_API_HTTP_ERROR_H
#define DCP_PLATFORM_API_HTTP_ERROR_H

#include <string_view>

namespace dcp {
struct GatewayHttpResponse;

/** @brief 公开错误编号独立于 HTTP 状态、内部枚举序号和算法原始返回值；只用于失败响应。 */
enum class HttpErrorCode : int
{
    kInvalidArgument = 101,
    kNotFound = 102,
    kUnsupportedMediaType = 103,
    kBodyTooLarge = 104,
    kMethodNotAllowed = 105,
    kNotAcceptable = 106,
    kUnavailable = 201,
    kExecutionFailed = 301,
    kTransportFailure = 401,
    kTimeout = 402,
    kInternal = 501
};

/** @brief 将明确的 HTTP 状态转换为通用入口错误；具体执行失败必须显式选择业务错误码。 */
HttpErrorCode HttpStatusErrorCode(int status) noexcept;
/** @brief 构造仅含整数 error_code 和字符串 error_message 的 JSON 失败正文，不携带内部身份或诊断。 */
GatewayHttpResponse MakeHttpErrorResponse(int status, HttpErrorCode code, std::string_view message);
}  // namespace dcp

#endif  // DCP_PLATFORM_API_HTTP_ERROR_H

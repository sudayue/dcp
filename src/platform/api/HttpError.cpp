#include "HttpError.h"

#include <nlohmann/json.hpp>

#include "HttpTypes.h"

namespace dcp {
HttpErrorCode HttpStatusErrorCode(int status) noexcept
{
    switch (status) {
        case 400:
            return HttpErrorCode::kInvalidArgument;
        case 404:
            return HttpErrorCode::kNotFound;
        case 405:
            return HttpErrorCode::kMethodNotAllowed;
        case 406:
            return HttpErrorCode::kNotAcceptable;
        case 413:
            return HttpErrorCode::kBodyTooLarge;
        case 415:
            return HttpErrorCode::kUnsupportedMediaType;
        case 502:
            return HttpErrorCode::kTransportFailure;
        case 503:
            return HttpErrorCode::kUnavailable;
        case 504:
            return HttpErrorCode::kTimeout;
        default:
            return HttpErrorCode::kInternal;
    }
}

GatewayHttpResponse MakeHttpErrorResponse(int status, HttpErrorCode code, std::string_view message)
{
    const nlohmann::json body{{"error_code", static_cast<int>(code)}, {"error_message", message}};
    GatewayHttpResponse response;
    response.status = status;
    // 错误说明可能已按字节截断；文本编码失败不能覆盖既定状态和错误码。
    response.body = body.dump(4, ' ', false, nlohmann::json::error_handler_t::replace);
    return response;
}
}  // namespace dcp

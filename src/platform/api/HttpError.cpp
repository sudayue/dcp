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
    const nlohmann::json body{{"code", static_cast<int>(code)}, {"message", message}};
    GatewayHttpResponse response;
    response.status = status;
    response.body = body.dump(4);
    return response;
}
}  // namespace dcp

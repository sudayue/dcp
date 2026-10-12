#include "PayloadContract.h"

namespace dcp {
std::optional<std::string> ValidatePayloadEncoding(PayloadEncoding encoding)
{
    if (encoding != PayloadEncoding::kJson && encoding != PayloadEncoding::kProtobuf) {
        return "编码必须明确指定为 JSON 或 Protobuf";
    }
    return std::nullopt;
}
}  // namespace dcp

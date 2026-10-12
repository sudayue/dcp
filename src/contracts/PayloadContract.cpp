#include "PayloadContract.h"

#include <tuple>

#include "ValueFormat.h"

namespace dcp {
bool operator==(const PayloadSchema& left, const PayloadSchema& right) noexcept
{
    return std::tie(left.id, left.version, left.encoding) == std::tie(right.id, right.version, right.encoding);
}
bool operator!=(const PayloadSchema& left, const PayloadSchema& right) noexcept
{
    return !(left == right);
}
std::optional<std::string> ValidatePayloadSchema(const PayloadSchema& schema)
{
    if (!IsValidIdentifier(schema.id)) {
        return "schema.id 必须为 1～128 字节的小写标识";
    }
    if (schema.version == 0) {
        return "schema.version 必须大于零";
    }
    if (schema.encoding != execution_contract::PayloadEncoding::kJson &&
        schema.encoding != execution_contract::PayloadEncoding::kProtobuf) {
        return "schema.encoding 必须为 JSON 或 Protobuf";
    }
    return std::nullopt;
}
}  // namespace dcp

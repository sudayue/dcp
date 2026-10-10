
#include "DataReference.h"

#include <tuple>

#include "PayloadSchema.h"
#include "ValueFormat.h"
#include "infra/identity/Uuid.h"

namespace dcp::data {
bool operator==(const DataReference& left, const DataReference& right) noexcept
{
    return std::tie(
               left.nodeInstanceId, left.producerInstanceId, left.objectId, left.schema, left.length, left.sha256
           ) ==
           std::tie(
               right.nodeInstanceId, right.producerInstanceId, right.objectId, right.schema, right.length, right.sha256
           );
}
bool operator!=(const DataReference& left, const DataReference& right) noexcept
{
    return !(left == right);
}

std::optional<std::string> ValidateReference(const DataReference& reference)
{
    if (!IsValidUuid(reference.nodeInstanceId) || !IsValidUuid(reference.producerInstanceId) ||
        !IsValidUuid(reference.objectId)) {
        return "DataRef 的节点、生产者和对象必须为有效 UUID";
    }
    if (auto error = ValidatePayloadSchema(reference.schema)) {
        return error;
    }
    if (reference.length == 0 || !IsCanonicalSha256(reference.sha256)) {
        return "DataRef的节点、生产者、对象、schema、长度或SHA-256非法";
    }
    return std::nullopt;
}
}  // namespace dcp::data


#include "DataReference.h"

#include <tuple>

#include "PluginDescriptor.h"
#include "infra/identity/Uuid.h"

namespace dcp::data {
bool operator==(const DataReference& left, const DataReference& right) noexcept
{
    return std::tie(
               left.nodeInstanceId, left.producerInstanceId, left.objectId, left.schemaId, left.schemaVersion,
               left.encoding, left.length, left.sha256
           ) ==
           std::tie(
               right.nodeInstanceId, right.producerInstanceId, right.objectId, right.schemaId, right.schemaVersion,
               right.encoding, right.length, right.sha256
           );
}
bool operator!=(const DataReference& left, const DataReference& right) noexcept
{
    return !(left == right);
}

std::optional<std::string> ValidateReference(const DataReference& reference)
{
    if (!IsValidUuid(reference.nodeInstanceId) || !IsValidUuid(reference.producerInstanceId) ||
        !IsValidUuid(reference.objectId) || !IsValidPluginId(reference.schemaId) || reference.schemaVersion == 0 ||
        (reference.encoding != execution_contract::PayloadEncoding::kJson &&
         reference.encoding != execution_contract::PayloadEncoding::kProtobuf) ||
        reference.length == 0 || reference.length > 1024ULL * 1024 * 1024 || !IsValidPackageDigest(reference.sha256)) {
        return "DataRef的节点、生产者、对象、schema、长度或SHA-256非法";
    }
    return std::nullopt;
}
}  // namespace dcp::data

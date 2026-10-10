/** @brief 不含路径或URL的生产者数据身份；端点只能由已验证登记解析。 */
#ifndef DCP_CONTRACTS_DATA_REFERENCE_H
#define DCP_CONTRACTS_DATA_REFERENCE_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "PayloadSchema.h"

namespace dcp::data {
inline constexpr std::size_t kInlineBytes = 64 * 1024;

struct DataReference
{
    std::string nodeInstanceId;
    std::string producerInstanceId;
    std::string objectId;
    PayloadSchema schema;
    std::uint64_t length = 0;
    std::string sha256;
};
bool operator==(const DataReference& left, const DataReference& right) noexcept;
bool operator!=(const DataReference& left, const DataReference& right) noexcept;
/** @brief 校验纯值身份与长度；无时钟、I/O或后台行为。 */
std::optional<std::string> ValidateReference(const DataReference& reference);
}  // namespace dcp::data
#endif

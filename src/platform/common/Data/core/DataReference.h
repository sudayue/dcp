/** @brief 不含路径或URL的生产者数据身份；端点只能由已验证登记解析。 */
#ifndef DCP_COMMON_DATA_CORE_DATA_REFERENCE_H
#define DCP_COMMON_DATA_CORE_DATA_REFERENCE_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "common/Execution/PayloadEncoding.h"

namespace dcp::data {
inline constexpr std::size_t kInlineBytes = 64 * 1024;
inline constexpr std::size_t kChunkBytes = 1024 * 1024;
inline constexpr std::size_t kConcurrentTransfers = 4;

/** @brief 通用数据资源只读事实；不参与授权、路由或容量事务。 */
struct DataStatistics
{
    std::size_t storedBytes = 0;
    std::size_t objects = 0;
    std::size_t leases = 0;
    std::size_t clientTransfers = 0;
    std::size_t serverTransfers = 0;
    std::uint64_t bytesRead = 0;
    std::uint64_t bytesServed = 0;
};

struct DataReference
{
    std::string nodeInstanceId;
    std::string producerInstanceId;
    std::string objectId;
    std::string schemaId;
    std::uint32_t schemaVersion = 1;
    execution_contract::PayloadEncoding encoding = execution_contract::PayloadEncoding::kJson;
    std::uint64_t length = 0;
    std::string sha256;
};
bool operator==(const DataReference& left, const DataReference& right) noexcept;
/** @brief 校验纯值身份与长度；无时钟、I/O或后台行为。 */
std::optional<std::string> ValidateReference(const DataReference& reference);
}  // namespace dcp::data
#endif

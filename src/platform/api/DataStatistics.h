#ifndef DCP_PLATFORM_API_DATA_STATISTICS_H
#define DCP_PLATFORM_API_DATA_STATISTICS_H

#include <cstddef>
#include <cstdint>

namespace dcp {
/** @brief Platform 聚合各独立数据快照的运维视图；不参与授权、路由或容量事务。 */
struct PlatformDataStatistics
{
    std::size_t storedBytes = 0;
    std::size_t objects = 0;
    std::size_t leases = 0;
    std::size_t clientTransfers = 0;
    std::size_t serverTransfers = 0;
    std::uint64_t bytesRead = 0;
    std::uint64_t bytesServed = 0;
};

}  // namespace dcp
#endif

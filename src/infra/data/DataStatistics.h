#ifndef DCP_INFRA_DATA_DATA_STATISTICS_H
#define DCP_INFRA_DATA_DATA_STATISTICS_H

#include <cstddef>
#include <cstdint>

namespace dcp::data {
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

}  // namespace dcp::data
#endif

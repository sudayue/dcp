#ifndef DCP_INFRA_DATA_DATA_OPTIONS_H
#define DCP_INFRA_DATA_DATA_OPTIONS_H

#include <cstddef>

namespace dcp::data {
inline constexpr std::size_t kChunkBytes = 1024 * 1024;
inline constexpr std::size_t kConcurrentTransfers = 4;
}  // namespace dcp::data
#endif

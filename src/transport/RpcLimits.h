#ifndef DCP_TRANSPORT_RPC_LIMITS_H
#define DCP_TRANSPORT_RPC_LIMITS_H

#include <cstdint>

namespace dcp {
/// brpc 单条消息正文上限，包含协议元数据；较大载荷通过多条独立消息分块交付，单位字节。
inline constexpr std::uint64_t kMaxRpcMessageBodyBytes = 4ULL * 1024 * 1024;
}  // namespace dcp

#endif  // DCP_TRANSPORT_RPC_LIMITS_H

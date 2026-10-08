#ifndef DCP_ACOUSTIC_CALCULATION_CODEC_H
#define DCP_ACOUSTIC_CALCULATION_CODEC_H

#include <cstddef>
#include <string>
#include <variant>

#include "acoustic/Contract/TlResult.h"

namespace dcp::acoustic {
inline constexpr std::size_t kMaxCalculationResultBytes = 256 * 1024 * 1024;
struct CalculationCodecFailure
{
    std::string message;
};
/** @brief 完整protobuf v1；先核对实际轴、回执和字节数，再一次分配输出。
 * 不建立第二份完整TL protobuf数组；失败不交付部分编码，maximumBytes可降低发布上限。
 */
std::variant<std::string, CalculationCodecFailure> EncodeCalculationResult(
    const TlResult& result, std::size_t maximumBytes = kMaxCalculationResultBytes
);
}  // namespace dcp::acoustic
#endif
#ifndef DCP_MODULES_ACOUSTIC_CODEC_CALCULATION_CODEC_H
#define DCP_MODULES_ACOUSTIC_CODEC_CALCULATION_CODEC_H

#include <cstddef>
#include <string>
#include <variant>

#include "MessageLimits.h"
#include "acoustic/Contract/TlResult.h"

namespace dcp::acoustic {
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

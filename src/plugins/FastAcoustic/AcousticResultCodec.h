#ifndef DCP_FAST_ACOUSTIC_RESULT_CODEC_H
#define DCP_FAST_ACOUSTIC_RESULT_CODEC_H

#include <cstddef>
#include <string>
#include <string_view>

#include "FastAcoustic.h"

namespace dcp::fast_acoustic_result {
/** BAC1完整长度；验证列维度，任何长度加乘溢出均失败。 */
std::size_t EncodedSize(const FastAcousticResult& result);
/** 按字段小端编码；超过完整字节额度时抛length_error，不返回部分结果。 */
std::string Encode(const FastAcousticResult& result, std::size_t maxBytes);
/** 独立拥有解码结果；拒绝未知块、版本、列类型、截断和尾随字节，保留浮点NaN位。 */
FastAcousticResult Decode(std::string_view bytes);
}  // namespace dcp::fast_acoustic_result
#endif

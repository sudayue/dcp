#ifndef DCP_MODULES_ACOUSTIC_CODEC_MESSAGE_LIMITS_H
#define DCP_MODULES_ACOUSTIC_CODEC_MESSAGE_LIMITS_H

#include <cstddef>

namespace dcp::acoustic {
// 线上字节合同：宿主广告、执行器和codec引用同一值；实例可降低，不能扩大。
inline constexpr std::size_t kMaxCalculationRequestBytes = 16 * 1024 * 1024;
inline constexpr std::size_t kMaxSectionMessageBytes = 64 * 1024 * 1024;
inline constexpr std::size_t kMaxSectionResultBytes = 32 * 1024 * 1024;
inline constexpr std::size_t kMaxCalculationResultBytes = 256 * 1024 * 1024;
// 完整结果每断面元数据上限；Workflow对每份准备/结果另预留同等元数据空间，场数组独立计费。
inline constexpr std::size_t kMaxCalculationSectionMetadataBytes = 32768;
}  // namespace dcp::acoustic

#endif  // DCP_MODULES_ACOUSTIC_CODEC_MESSAGE_LIMITS_H

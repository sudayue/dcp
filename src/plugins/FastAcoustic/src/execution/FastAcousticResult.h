#ifndef DCP_PLUGINS_FAST_ACOUSTIC_RESULT_H
#define DCP_PLUGINS_FAST_ACOUSTIC_RESULT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace dcp::fast_acoustic {

/** @brief 单方位完整 TL 场；TLout[iz * NRr + ir] 的单位为 dB。字段名称与原核一致。 */
struct FastAcousticResult
{
    std::uint32_t NRz = 0;
    std::uint32_t NRr = 0;
    std::uint32_t NumThreads = 0;  ///< 本次实际求解线程数。
    std::vector<double> TLout;
};

inline constexpr std::size_t kFieldHeaderSize = 32;
inline constexpr std::size_t kMaxFieldResultBytes = 32 * 1024 * 1024;
inline constexpr std::size_t kMaxFieldCells = 4000000;

enum class FastAcousticEncodingFailureCode
{
    kInvalidArgument,
    kCapacity,
};

struct FastAcousticEncodingFailure
{
    FastAcousticEncodingFailureCode code;
    std::string message;
};

/** @brief 将完整 TL 编码为 BTL1 小端正文；维度、长度、有限值和额度在分配前核对。
 * @param result 原核交付的完整结果，只在调用期间借用。
 * @param maxBytes 包含 32 字节头的结果额度，不得放宽协议硬上限。
 * @return 拥有型正文字节或输入/容量诊断；分配异常由执行边界处理。
 */
std::variant<std::string, FastAcousticEncodingFailure> EncodeFastAcousticResult(
    const FastAcousticResult& result, std::size_t maxBytes = kMaxFieldResultBytes
);

}  // namespace dcp::fast_acoustic
#endif  // DCP_PLUGINS_FAST_ACOUSTIC_RESULT_H

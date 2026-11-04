#ifndef DCP_FAST_ACOUSTIC_RESULT_CODEC_H
#define DCP_FAST_ACOUSTIC_RESULT_CODEC_H

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <vector>

#include "AcousticResultFormat.h"

namespace fast_acoustic_result {
/** @brief 按字段读取小端标量；不要求正文对齐，越界抛 invalid_argument。 */
template <typename TValue>
TValue ReadScalar(std::string_view bytes, std::size_t offset)
{
    static_assert(std::is_arithmetic_v<TValue>);
    if (offset > bytes.size() || sizeof(TValue) > bytes.size() - offset) {
        throw std::invalid_argument("声学标量正文截断");
    }
    TValue value;
    if constexpr (std::endian::native == std::endian::little || sizeof(TValue) == 1) {
        std::memcpy(&value, bytes.data() + offset, sizeof(TValue));
    } else {
        std::array<char, sizeof(TValue)> reversed;
        std::reverse_copy(bytes.data() + offset, bytes.data() + offset + sizeof(TValue), reversed.begin());
        std::memcpy(&value, reversed.data(), sizeof(TValue));
    }
    return value;
}
/** @brief 已验证的固定结果视图；所有字节切片借用原始正文，不拥有数值数组。 */
struct ResultPartView
{
    ResultKind kind = ResultKind::kTl;
    ResultStatus status = ResultStatus::kAvailable;
    std::uint64_t count = 0;
    std::uint32_t sourceCount = 0;
    std::uint32_t frequencyCount = 0;
    std::uint32_t groupCount = 0;
    std::string_view body;
    std::string_view values;
    std::string_view ends;
    std::string_view descriptors;
    std::array<std::uint32_t, 6> coordinateCounts{};
};
struct ResultView
{
    RequestContext context;
    std::vector<ResultPartView> parts;
    const ResultPartView* Find(ResultKind kind) const noexcept;
};
/** @brief 按关联请求验证小端固定正文；损坏数量/终点、尾随字节及TL非有限值均拒绝。 */
ResultView Decode(std::string_view bytes, const RequestContext& context);
}  // namespace fast_acoustic_result
#endif

#ifndef DCP_FAST_ACOUSTIC_RESULT_CBOR_H
#define DCP_FAST_ACOUSTIC_RESULT_CBOR_H

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <vector>

#include "AcousticResult.h"

namespace fast_acoustic_result {
/** @brief RFC8746数值视图；借用原始正文，不要求对齐，不拥有全量数值副本。 */
struct NumericArray
{
    std::uint64_t tag = 0;
    std::string_view bytes;
    std::size_t Width() const;
    std::size_t Size() const { return bytes.size() / Width(); }
    template <typename TValue>
    TValue Read(std::size_t index) const
    {
        std::uint64_t expected;
        if constexpr (std::is_same_v<TValue, double>)
            expected = 86;
        else if constexpr (std::is_same_v<TValue, float>)
            expected = 85;
        else if constexpr (std::is_same_v<TValue, std::int32_t>)
            expected = 78;
        else if constexpr (std::is_same_v<TValue, std::uint32_t>)
            expected = 70;
        else {
            static_assert(std::is_same_v<TValue, std::uint8_t>);
            expected = 64;
        }
        if (tag != expected || index >= Size())
            throw std::invalid_argument("声学数值标签或索引不匹配");
        TValue value;
        const auto* source = bytes.data() + index * sizeof(TValue);
        if constexpr (std::endian::native == std::endian::little || sizeof(TValue) == 1) {
            std::memcpy(&value, source, sizeof(value));
        } else {
            auto* target = reinterpret_cast<unsigned char*>(&value);
            for (std::size_t i = 0; i < sizeof(TValue); ++i)
                target[i] = source[sizeof(TValue) - i - 1];
        }
        return value;
    }
    double Number(std::size_t index) const;
};
struct NamedArray
{
    std::string_view name;
    NumericArray values;
};
struct RecordBlockView
{
    std::size_t count = 0;
    std::vector<NamedArray> columns;
    const NumericArray& Column(std::string_view name) const;
};
/** @brief 自描述结果视图；所有字节切片借用正文，须保活正文至读取结束。 */
struct ResultPartView
{
    ResultKind kind = ResultKind::kTl;
    ResultStatus status = ResultStatus::kAvailable;
    std::string_view body;
    std::vector<std::uint32_t> shape;
    NumericArray values;
    std::vector<NamedArray> coordinates;
    std::vector<RecordBlockView> blocks;
    std::vector<RecordBlockView> descriptorBlocks;
    std::vector<RecordBlockView> pointBlocks;
    std::vector<NumericArray> groupEnds;
    std::uint64_t count = 0;
    std::uint32_t sourceCount = 0;
    std::uint32_t frequencyCount = 0;
    std::uint32_t groupCount = 0;
    bool phaseAvailable = false;
    std::uint32_t EndAt(std::size_t group) const;
    const NumericArray& Coordinate(std::string_view name) const;
};
struct ResultView
{
    std::string_view runType;
    std::vector<ResultPartView> parts;
    const ResultPartView* Find(ResultKind kind) const noexcept;
};
/** @brief 校验一个完整acoustic_cbor_v1正文的基础结构并建立视图，不依赖请求网格或原核。
 * @throws invalid_argument 正文截断、结构、标签、列长、shape或分组终点不一致。
 * @note 记录列按名称借用；使用者通过Column(name).Read<T>()核对实际消费列的名称与精度。
 * 不维护第二份完整科学字段表，不重新校验物理输入或调用求解。
 */
ResultView Decode(std::string_view bytes);
}  // namespace fast_acoustic_result
#endif

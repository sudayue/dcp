#ifndef DCP_FAST_ACOUSTIC_RESULT_CODEC_H
#define DCP_FAST_ACOUSTIC_RESULT_CODEC_H

#include <array>
#include <bit>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "AcousticResultFormat.h"

namespace dcp::fast_acoustic_result {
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
        char reversed[sizeof(TValue)];
        for (std::size_t i = 0; i < sizeof(TValue); ++i) {
            reversed[i] = bytes[offset + sizeof(TValue) - 1 - i];
        }
        std::memcpy(&value, reversed, sizeof(TValue));
    }
    return value;
}
/** @brief 读取独立固定记录值，不复制或解释原核对象布局。 */
template <typename TRecord>
TRecord ReadRecord(std::string_view bytes, std::size_t offset)
{
    TRecord record;
    VisitRecordFields(record, [&](std::string_view, auto& field) {
        using TValue = std::remove_reference_t<decltype(field)>;
        field = ReadScalar<TValue>(bytes, offset);
        offset += sizeof(TValue);
    });
    return record;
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
bool SupportsResult(RunMode mode, std::uint32_t frequencyCount, ResultKind kind) noexcept;
RunMode ReadMode(std::string_view name);
std::string_view ModeName(RunMode mode);
ResultKind ReadKind(std::string_view name);
std::string_view KindName(ResultKind kind);
std::vector<ResultKind> DefaultParts(RunMode mode, std::uint32_t frequencyCount);
void ValidateContext(const RequestContext& context);
/** @brief 有界最终二进制正文写入器；只负责精确字节交付，不保存线上目录或分段状态机。 */
class ResultWriter final
{
public:
    explicit ResultWriter(std::size_t totalBytes, std::size_t maxBytes = kMaxResultBytes);
    std::string Finish();
    template <typename TValue>
    void Write(TValue value)
    {
        static_assert(std::is_arithmetic_v<TValue>);
        std::array<char, sizeof(TValue)> bytes;
        StoreScalar(bytes.data(), value);
        Append({bytes.data(), bytes.size()});
    }
    template <typename TValue>
    void WriteValues(std::span<const TValue> values)
    {
        static_assert(std::is_arithmetic_v<TValue>);
        if constexpr (std::endian::native == std::endian::little || sizeof(TValue) == 1) {
            Append({reinterpret_cast<const char*>(values.data()), values.size_bytes()});
        } else {
            for (auto value : values) {
                Write(value);
            }
        }
    }
    /** @brief 借用标准 complex<float> 的实/虚标量序列；不依赖原核类型或任意结构体布局。 */
    void WriteComplexValues(std::span<const std::complex<float>> values)
    {
        if (values.size() > kMaxResultBytes / (2 * sizeof(float))) {
            throw std::length_error("声学复场数量超过结果容量");
        }
        // C++ 的 complex 数组访问保证 real/imag 标量相邻；仍由 WriteValues 负责小端编码。
        WriteValues<float>({reinterpret_cast<const float*>(values.data()), values.size() * 2});
    }
    template <typename TRecord>
    void WriteRecord(const TRecord& record)
    {
        std::array<char, RecordBytes<TRecord>()> bytes;
        std::size_t offset = 0;
        VisitRecordFields(record, [&](std::string_view, const auto& value) {
            StoreScalar(bytes.data() + offset, value);
            offset += sizeof(value);
        });
        Append({bytes.data(), bytes.size()});
    }

private:
    template <typename TValue>
    static void StoreScalar(char* bytes, TValue value)
    {
        static_assert(std::is_arithmetic_v<TValue>);
        std::memcpy(bytes, &value, sizeof(TValue));
        if constexpr (std::endian::native == std::endian::big && sizeof(TValue) > 1) {
            for (std::size_t i = 0; i < sizeof(TValue) / 2; ++i) {
                std::swap(bytes[i], bytes[sizeof(TValue) - 1 - i]);
            }
        }
    }
    void Append(std::string_view bytes);
    std::string m_bytes;
    std::size_t m_totalBytes = 0;
    bool m_finished = false;
};
}  // namespace dcp::fast_acoustic_result
#endif

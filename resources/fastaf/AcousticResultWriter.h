#ifndef DCP_FAST_ACOUSTIC_RESULT_WRITER_H
#define DCP_FAST_ACOUSTIC_RESULT_WRITER_H

#include <algorithm>
#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "AcousticResultFormat.h"

namespace fast_acoustic_result {
/** @brief 有界最终二进制正文写入器；一次预留精确长度，失败不交付部分正文。 */
class ResultWriter final
{
public:
    /** @brief 预留完整正文；超过本次额度或统一上限时抛 length_error。 */
    explicit ResultWriter(std::size_t totalBytes, std::size_t maxBytes = kMaxResultBytes)
        : m_totalBytes(totalBytes)
    {
        if (totalBytes > std::min(maxBytes, kMaxResultBytes))
            throw std::length_error("声学完整结果超过额度");
        m_bytes.reserve(totalBytes);
    }

    /** @brief 仅在恰好写满时移动交付正文；重复交付或未写满抛 logic_error。 */
    std::string Finish()
    {
        if (m_finished || m_bytes.size() != m_totalBytes)
            throw std::logic_error("声学结果尚未完整写出");
        m_finished = true;
        return std::move(m_bytes);
    }

    /** @brief 按小端写入一个标量；超出预留长度或交付后写入抛 length_error。 */
    template <typename TValue>
    void Write(TValue value)
    {
        static_assert(std::is_arithmetic_v<TValue>);
        std::array<char, sizeof(TValue)> bytes;
        StoreScalar(bytes.data(), value);
        Append({bytes.data(), bytes.size()});
    }

    /** @brief 同步借用连续标量并写入小端正文；指针须覆盖 count 个有效值。 */
    template <typename TValue>
    void WriteValues(const TValue* values, std::size_t count)
    {
        static_assert(std::is_arithmetic_v<TValue>);
        if (IsLittleEndian() || sizeof(TValue) == 1) {
            Append({reinterpret_cast<const char*>(values), count * sizeof(TValue)});
        } else {
            for (std::size_t index = 0; index < count; ++index) {
                Write(values[index]);
            }
        }
    }

    template <typename TValue, std::size_t Size>
    void WriteValues(const std::array<TValue, Size>& values)
    {
        WriteValues(values.data(), values.size());
    }

    template <typename TValue, typename Allocator>
    void WriteValues(const std::vector<TValue, Allocator>& values)
    {
        WriteValues(values.data(), values.size());
    }

    /** @brief 借用标准 complex<float> 的实/虚标量序列；不复制原核结构体布局。 */
    void WriteComplexValues(const std::complex<float>* values, std::size_t count)
    {
        // C++ 保证 complex 数组的 real/imag 标量相邻；字节序由 WriteValues 处理。
        WriteValues(reinterpret_cast<const float*>(values), count * 2);
    }

private:
    static bool IsLittleEndian() noexcept
    {
        const std::uint16_t marker = 1;
        return *reinterpret_cast<const unsigned char*>(&marker) == 1;
    }

    template <typename TValue>
    static void StoreScalar(char* bytes, TValue value)
    {
        std::memcpy(bytes, &value, sizeof(TValue));
        if (!IsLittleEndian() && sizeof(TValue) > 1) {
            std::reverse(bytes, bytes + sizeof(TValue));
        }
    }

    void Append(std::string_view bytes)
    {
        if (m_finished || bytes.size() > m_totalBytes - m_bytes.size())
            throw std::length_error("声学结果写出长度超额");
        if (!bytes.empty())
            m_bytes.append(bytes.data(), bytes.size());
    }

    std::string m_bytes;
    std::size_t m_totalBytes = 0;
    bool m_finished = false;
};
}  // namespace fast_acoustic_result
#endif

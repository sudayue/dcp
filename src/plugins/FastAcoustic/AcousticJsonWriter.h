#ifndef DCP_FAST_ACOUSTIC_JSON_WRITER_H
#define DCP_FAST_ACOUSTIC_JSON_WRITER_H

#include <algorithm>
#include <charconv>
#include <cmath>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "AcousticResultFormat.h"

namespace dcp::fast_acoustic_plugin {
/** @brief 有界逐值JSON输出；只拥有最终UTF-8正文和容器栈，不建立结果DOM。 */
class AcousticJsonWriter final
{
public:
    AcousticJsonWriter(std::size_t maxBytes, std::function<void()> checkStop)
        : m_maxBytes(std::min(maxBytes, fast_acoustic_result::kMaxResultBytes))
        , m_checkStop(std::move(checkStop))
    {
        m_bytes.reserve(std::min(m_maxBytes, std::size_t{65536}));
    }
    void Object()
    {
        Prefix();
        Append("{");
        m_stack.push_back({true, true, false});
    }
    void Array()
    {
        Prefix();
        Append("[");
        m_stack.push_back({true, false, false});
    }
    void End()
    {
        if (m_stack.empty() || m_stack.back().expectValue)
            throw std::logic_error("JSON容器尚未完整写出");
        Append(m_stack.back().object ? "}" : "]");
        m_stack.pop_back();
    }
    void Key(std::string_view name)
    {
        if (m_stack.empty() || !m_stack.back().object || m_stack.back().expectValue)
            throw std::logic_error("JSON键位置无效");
        auto& frame = m_stack.back();
        if (!frame.first)
            Append(",");
        frame.first = false;
        Quoted(name);
        Append(":");
        frame.expectValue = true;
    }
    void String(std::string_view value)
    {
        Prefix();
        Quoted(value);
    }
    void Boolean(bool value)
    {
        Prefix();
        Append(value ? "true" : "false");
    }
    template <typename TValue>
    void Number(TValue value)
    {
        static_assert(std::is_arithmetic_v<TValue>);
        if constexpr (std::is_floating_point_v<TValue>) {
            if (!std::isfinite(value)) {
                if (std::isnan(value))
                    String("NaN");
                else
                    String(std::signbit(value) ? "-Infinity" : "Infinity");
                return;
            }
        }
        Prefix();
        char buffer[128];
        std::to_chars_result result;
        if constexpr (std::is_floating_point_v<TValue>) {
            result = std::to_chars(
                buffer, buffer + sizeof(buffer), value, std::chars_format::general,
                std::numeric_limits<TValue>::max_digits10
            );
        } else {
            result = std::to_chars(buffer, buffer + sizeof(buffer), value);
        }
        if (result.ec != std::errc{})
            throw std::runtime_error("JSON数值格式化失败");
        Append({buffer, static_cast<std::size_t>(result.ptr - buffer)});
    }
    template <typename TRecord>
    void Record(const TRecord& record)
    {
        Object();
        fast_acoustic_result::VisitRecordFields(record, [&](std::string_view name, const auto& value) {
            Key(name);
            Number(value);
        });
        End();
    }
    std::string Finish()
    {
        if (!m_rootWritten || !m_stack.empty())
            throw std::logic_error("JSON正文尚未完整写出");
        m_checkStop();
        return std::move(m_bytes);
    }

private:
    struct Frame
    {
        bool first;
        bool object;
        bool expectValue;
    };
    void Prefix()
    {
        if (m_stack.empty()) {
            if (m_rootWritten)
                throw std::logic_error("JSON只能有一个根值");
            m_rootWritten = true;
        } else if (m_stack.back().object) {
            if (!m_stack.back().expectValue)
                throw std::logic_error("JSON值缺少键");
            m_stack.back().expectValue = false;
        } else {
            if (!m_stack.back().first)
                Append(",");
            m_stack.back().first = false;
        }
    }
    void Quoted(std::string_view value)
    {
        Append("\"");
        for (unsigned char ch : value) {
            if (ch == '"' || ch == '\\') {
                char escaped[]{'\\', static_cast<char>(ch)};
                Append({escaped, sizeof(escaped)});
            } else if (ch < 0x20) {
                constexpr std::string_view kHex = "0123456789abcdef";
                char escaped[]{'\\', 'u', '0', '0', kHex[ch >> 4], kHex[ch & 15]};
                Append({escaped, sizeof(escaped)});
            } else {
                char byte = static_cast<char>(ch);
                Append({&byte, 1});
            }
        }
        Append("\"");
    }
    void Append(std::string_view value)
    {
        if (value.size() > m_maxBytes - m_bytes.size())
            throw std::length_error("JSON实际UTF-8正文超过结果额度");
        m_bytes.append(value.data(), value.size());
        if (m_bytes.size() >= m_nextCheck) {
            m_checkStop();
            m_nextCheck = m_bytes.size() + 65536;
        }
    }
    std::string m_bytes;
    std::vector<Frame> m_stack;
    std::size_t m_maxBytes;
    std::size_t m_nextCheck = 0;
    std::function<void()> m_checkStop;
    bool m_rootWritten = false;
};
}  // namespace dcp::fast_acoustic_plugin
#endif

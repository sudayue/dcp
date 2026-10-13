#ifndef DCP_ACOUSTIC_PROTOCOL_CODEC_WIRE_H
#define DCP_ACOUSTIC_PROTOCOL_CODEC_WIRE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace dcp::acoustic::codec_detail {
// 具体容量异常由 CodecValues 声明；线格式 writer 抛 length_error，边界统一归入 kCapacity。
struct WireField
{
    std::uint32_t number = 0;
    unsigned type = 0;
    std::uint64_t scalar = 0;
    std::string_view bytes;
    std::size_t encodedSize = 0;
};

/** @brief 只读线格式，不分配消息；返回字段视图借用完整接收正文。 */
class WireReader final
{
public:
    explicit WireReader(std::string_view bytes)
        : m_bytes(bytes)
    {
    }

    bool Next(WireField& field)
    {
        if (m_position == m_bytes.size()) {
            return false;
        }
        const auto before = m_position;
        const auto tag = Varint();
        if ((tag >> 3U) == 0 || (tag >> 3U) > 0x1fffffffU) {
            throw std::invalid_argument("声学 v2 字段标签无效");
        }
        field = {};
        field.number = static_cast<std::uint32_t>(tag >> 3U);
        field.type = static_cast<unsigned>(tag & 7U);
        switch (field.type) {
            case 0:
                field.scalar = Varint();
                break;
            case 1:
                field.scalar = Fixed(8);
                break;
            case 2: {
                const auto length = Varint();
                if (length > m_bytes.size() - m_position) {
                    throw std::invalid_argument("声学 v2 字段长度截断或溢出");
                }
                field.bytes = m_bytes.substr(m_position, static_cast<std::size_t>(length));
                m_position += static_cast<std::size_t>(length);
                break;
            }
            case 5:
                field.scalar = Fixed(4);
                break;
            default:
                throw std::invalid_argument("声学 v2 不支持该 wire type");
        }
        field.encodedSize = m_position - before;
        return true;
    }

private:
    std::uint64_t Varint()
    {
        std::uint64_t result = 0;
        for (unsigned index = 0; index < 10; ++index) {
            if (m_position == m_bytes.size()) {
                throw std::invalid_argument("声学 v2 varint 截断");
            }
            const auto value = static_cast<unsigned char>(m_bytes[m_position++]);
            if (index == 9 && value > 1) {
                throw std::invalid_argument("声学 v2 varint 超出 uint64");
            }
            result |= static_cast<std::uint64_t>(value & 127U) << (index * 7U);
            if ((value & 128U) == 0) {
                return result;
            }
        }
        throw std::invalid_argument("声学 v2 varint 超长");
    }

    std::uint64_t Fixed(unsigned count)
    {
        if (count > m_bytes.size() - m_position) {
            throw std::invalid_argument("声学 v2 固定字段截断");
        }
        std::uint64_t result = 0;
        for (unsigned index = 0; index < count; ++index) {
            result |= static_cast<std::uint64_t>(static_cast<unsigned char>(m_bytes[m_position++])) << (index * 8U);
        }
        return result;
    }

    std::string_view m_bytes;
    std::size_t m_position = 0;
};

inline double DoubleValue(std::uint64_t bits)
{
    static_assert(sizeof(double) == sizeof(bits), "protobuf double 必须为 64 位");
    double value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

inline std::size_t DoubleCount(std::string_view message, std::uint32_t number)
{
    WireReader reader(message);
    WireField field;
    std::size_t count = 0;
    while (reader.Next(field)) {
        if (field.number != number) {
            continue;
        }
        const auto addition = field.type == 1 ? 1U : field.bytes.size() / sizeof(double);
        if (addition > std::numeric_limits<std::size_t>::max() - count) {
            throw std::invalid_argument("声学 v2 数组数量溢出");
        }
        count += addition;
    }
    return count;
}

inline void AppendDoubles(const WireField& field, std::vector<double>& values)
{
    if (field.type == 1) {
        values.push_back(DoubleValue(field.scalar));
        return;
    }
    for (std::size_t offset = 0; offset < field.bytes.size(); offset += sizeof(double)) {
        std::uint64_t bits = 0;
        for (unsigned index = 0; index < sizeof(double); ++index) {
            bits |= static_cast<std::uint64_t>(static_cast<unsigned char>(field.bytes[offset + index])) << (index * 8U);
        }
        values.push_back(DoubleValue(bits));
    }
}

/** @brief 先计长再写入预分配正文；直接借用领域数组，不创建 protobuf repeated 数组副本。 */
class WireWriter final
{
public:
    explicit WireWriter(std::size_t maximum, std::string* output = nullptr)
        : m_maximum(maximum)
        , m_output(output)
    {
    }

    std::size_t Size() const noexcept { return m_size; }

    void UInt(std::uint32_t field, std::uint64_t value)
    {
        Varint(static_cast<std::uint64_t>(field) << 3U);
        Varint(value);
    }

    void Double(std::uint32_t field, double value)
    {
        Varint((static_cast<std::uint64_t>(field) << 3U) | 1U);
        std::uint64_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        Fixed(bits);
    }

    void Text(std::uint32_t field, std::string_view value)
    {
        Varint((static_cast<std::uint64_t>(field) << 3U) | 2U);
        Varint(value.size());
        Raw(value.data(), value.size());
    }

    template <class TEncode>
    void Message(std::uint32_t field, const TEncode& encode)
    {
        WireWriter measure(m_maximum);
        encode(measure);
        Varint((static_cast<std::uint64_t>(field) << 3U) | 2U);
        Varint(measure.Size());
        if (m_output) {
            encode(*this);
        } else {
            Advance(measure.Size());
        }
    }

    void Doubles(std::uint32_t field, const std::vector<double>& values)
    {
        if (values.empty()) {
            return;
        }
        if (values.size() > m_maximum / sizeof(double)) {
            throw std::length_error("声学 v2 数组编码长度超限");
        }
        const auto length = values.size() * sizeof(double);
        Varint((static_cast<std::uint64_t>(field) << 3U) | 2U);
        Varint(length);
        if (!m_output) {
            Advance(length);
            return;
        }
        for (const double value : values) {
            std::uint64_t bits;
            std::memcpy(&bits, &value, sizeof(bits));
            Fixed(bits);
        }
    }

private:
    void Advance(std::size_t count)
    {
        if (count > m_maximum - m_size || (m_output && count > m_output->size() - m_size)) {
            throw std::length_error("声学 v2 编码超过发布字节预算");
        }
        m_size += count;
    }

    void Raw(const char* data, std::size_t count)
    {
        const auto offset = m_size;
        Advance(count);
        if (m_output && count != 0) {
            std::memcpy(m_output->data() + offset, data, count);
        }
    }

    void Varint(std::uint64_t value)
    {
        std::array<char, 10> buffer{};
        std::size_t count = 0;
        while (value >= 128) {
            buffer[count++] = static_cast<char>((value & 127U) | 128U);
            value >>= 7U;
        }
        buffer[count++] = static_cast<char>(value);
        Raw(buffer.data(), count);
    }

    void Fixed(std::uint64_t value)
    {
        std::array<char, 8> buffer{};
        for (unsigned index = 0; index < buffer.size(); ++index) {
            buffer[index] = static_cast<char>(value >> (index * 8U));
        }
        Raw(buffer.data(), buffer.size());
    }

    std::size_t m_maximum;
    std::string* m_output;
    std::size_t m_size = 0;
};

template <class TEncode>
std::string Encode(std::size_t maximum, const TEncode& encode)
{
    WireWriter measure(maximum);
    encode(measure);
    std::string bytes(measure.Size(), '\0');
    WireWriter writer(maximum, &bytes);
    encode(writer);
    if (writer.Size() != bytes.size()) {
        throw std::runtime_error("声学 v2 计长与实际编码不一致");
    }
    return bytes;
}
}  // namespace dcp::acoustic::codec_detail

#endif  // DCP_ACOUSTIC_PROTOCOL_CODEC_WIRE_H

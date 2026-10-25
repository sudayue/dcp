#include "AcousticResultCodec.h"

#include <cstring>
#include <limits>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace dcp::fast_acoustic_result {
namespace {
static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559);

std::size_t AddSize(std::size_t left, std::size_t right)
{
    if (right > std::numeric_limits<std::size_t>::max() - left)
        throw std::length_error("BAC1 长度溢出");
    return left + right;
}

std::size_t Size(std::uint64_t value)
{
    if (value > std::numeric_limits<std::size_t>::max())
        throw std::length_error("BAC1 长度不可表示");
    return static_cast<std::size_t>(value);
}

std::uint32_t Count(std::size_t value)
{
    if (value > std::numeric_limits<std::uint32_t>::max())
        throw std::length_error("BAC1 数量不可表示");
    return static_cast<std::uint32_t>(value);
}

std::uint64_t Elements(const std::vector<std::uint64_t>& shape)
{
    std::uint64_t count = 1;
    for (const auto dimension : shape) {
        if (dimension && count > std::numeric_limits<std::uint64_t>::max() / dimension)
            throw std::length_error("BAC1 维度溢出");
        count *= dimension;
    }
    return count;
}

class Writer
{
public:
    explicit Writer(std::string* output = nullptr)
        : m_output(output)
    {
    }
    void Bytes(std::string_view bytes)
    {
        const auto next = AddSize(m_position, bytes.size());
        if (m_output && !bytes.empty()) {
            if (next > m_output->size())
                throw std::length_error("BAC1 写出长度不一致");
            std::memcpy(m_output->data() + m_position, bytes.data(), bytes.size());
        }
        m_position = next;
    }
    template <typename T>
    void Scalar(T value)
    {
        using Bits = std::conditional_t<
            sizeof(T) == 8, std::uint64_t, std::conditional_t<sizeof(T) == 4, std::uint32_t, std::uint8_t>>;
        Bits bits = 0;
        std::memcpy(&bits, &value, sizeof(T));
        char bytes[sizeof(T)];
        for (std::size_t i = 0; i < sizeof(T); ++i)
            bytes[i] = static_cast<char>((bits >> (8 * i)) & 0xff);
        Bytes({bytes, sizeof(T)});
    }
    std::size_t Position() const { return m_position; }

private:
    std::string* m_output;
    std::size_t m_position = 0;
};

void WriteBlock(Writer& writer, const FastAcousticResultBlock& block, std::string_view metadata)
{
    writer.Scalar<std::uint64_t>(metadata.size());
    writer.Bytes(metadata);
    writer.Scalar(Count(block.columns.size()));
    std::set<std::string> names;
    for (const auto& column : block.columns) {
        if (column.name.empty() || !names.insert(column.name).second)
            throw std::invalid_argument("BAC1 列名为空或重复");
        writer.Scalar(Count(column.name.size()));
        writer.Bytes(column.name);
        writer.Scalar(static_cast<std::uint32_t>(column.values.index() + 1));
        writer.Scalar(Count(column.dimensions.size()));
        for (const auto dimension : column.dimensions)
            writer.Scalar(dimension);
        const auto count = Elements(column.dimensions);
        std::visit(
            [&](const auto& values) {
                if (values.size() != count)
                    throw std::invalid_argument("BAC1 列维度与长度不一致");
                writer.Scalar(count);
                // 连续原生标量在小端机器可整段复制，避免逐值编码的额外开销。
                const std::uint16_t endian = 1;
                if (*reinterpret_cast<const unsigned char*>(&endian) == 1) {
                    using T = typename std::decay_t<decltype(values)>::value_type;
                    if (values.size() > std::numeric_limits<std::size_t>::max() / sizeof(T))
                        throw std::length_error("BAC1 列字节数溢出");
                    if (!values.empty())
                        writer.Bytes({reinterpret_cast<const char*>(values.data()), values.size() * sizeof(T)});
                } else {
                    for (const auto value : values)
                        writer.Scalar(value);
                }
            },
            column.values
        );
    }
}

struct Prepared
{
    std::vector<std::string> metadata;
    std::vector<std::size_t> lengths;
    std::size_t size = 8;
};

Prepared Prepare(const FastAcousticResult& result)
{
    if (result.blocks.empty() || result.blocks.front().type != FastAcousticBlockType::kMetadata)
        throw std::invalid_argument("BAC1 首块必须是元数据");
    Prepared prepared;
    Count(result.blocks.size());
    for (std::size_t i = 0; i < result.blocks.size(); ++i) {
        const auto& block = result.blocks[i];
        const auto type = static_cast<std::uint32_t>(block.type);
        if (type < 1 || type > 9 || (i && type == 1) || !block.metadata.is_object())
            throw std::invalid_argument("BAC1 块类型或元数据不合法");
        prepared.metadata.push_back(block.metadata.dump());
        Writer counter;
        WriteBlock(counter, block, prepared.metadata.back());
        prepared.lengths.push_back(counter.Position());
        prepared.size = AddSize(AddSize(prepared.size, 16), counter.Position());
    }
    return prepared;
}

class Reader
{
public:
    explicit Reader(std::string_view bytes)
        : m_bytes(bytes)
    {
    }
    std::string_view Take(std::size_t count)
    {
        if (count > m_bytes.size())
            throw std::invalid_argument("BAC1 正文截断");
        const auto result = m_bytes.substr(0, count);
        m_bytes.remove_prefix(count);
        return result;
    }
    template <typename T>
    T Scalar()
    {
        using Bits = std::conditional_t<
            sizeof(T) == 8, std::uint64_t, std::conditional_t<sizeof(T) == 4, std::uint32_t, std::uint8_t>>;
        const auto bytes = Take(sizeof(T));
        Bits bits = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i)
            bits |= static_cast<Bits>(static_cast<unsigned char>(bytes[i])) << (8 * i);
        T value;
        std::memcpy(&value, &bits, sizeof(T));
        return value;
    }
    std::size_t Remaining() const { return m_bytes.size(); }

private:
    std::string_view m_bytes;
};

template <typename T>
std::vector<T> ReadValues(Reader& reader, std::uint64_t count)
{
    if (count > reader.Remaining() / sizeof(T))
        throw std::invalid_argument("BAC1 列数据截断");
    std::vector<T> values(Size(count));
    const std::uint16_t endian = 1;
    if (*reinterpret_cast<const unsigned char*>(&endian) == 1) {
        const auto bytes = reader.Take(values.size() * sizeof(T));
        if (!bytes.empty())
            std::memcpy(values.data(), bytes.data(), bytes.size());
    } else {
        for (auto& value : values)
            value = reader.Scalar<T>();
    }
    return values;
}

FastAcousticResultBlock ReadBlock(FastAcousticBlockType type, std::string_view bytes)
{
    Reader reader(bytes);
    FastAcousticResultBlock block{type};
    const auto metadata = reader.Take(Size(reader.Scalar<std::uint64_t>()));
    block.metadata = nlohmann::json::parse(metadata.begin(), metadata.end());
    if (!block.metadata.is_object())
        throw std::invalid_argument("BAC1 块元数据必须是对象");
    const auto count = reader.Scalar<std::uint32_t>();
    if (count > reader.Remaining() / 20)
        throw std::invalid_argument("BAC1 列数超出正文");
    std::set<std::string> names;
    for (std::uint32_t i = 0; i < count; ++i) {
        FastAcousticColumn column;
        column.name = std::string(reader.Take(reader.Scalar<std::uint32_t>()));
        if (column.name.empty() || !names.insert(column.name).second)
            throw std::invalid_argument("BAC1 列名为空或重复");
        const auto scalar = reader.Scalar<std::uint32_t>();
        const auto rank = reader.Scalar<std::uint32_t>();
        if (rank > reader.Remaining() / 8)
            throw std::invalid_argument("BAC1 维度截断");
        for (std::uint32_t j = 0; j < rank; ++j)
            column.dimensions.push_back(reader.Scalar<std::uint64_t>());
        const auto elements = reader.Scalar<std::uint64_t>();
        if (elements != Elements(column.dimensions))
            throw std::invalid_argument("BAC1 列维度不一致");
        switch (scalar) {
            case 1:
                column.values = ReadValues<std::int32_t>(reader, elements);
                break;
            case 2:
                column.values = ReadValues<std::uint64_t>(reader, elements);
                break;
            case 3:
                column.values = ReadValues<float>(reader, elements);
                break;
            case 4:
                column.values = ReadValues<double>(reader, elements);
                break;
            case 5:
                column.values = ReadValues<std::uint8_t>(reader, elements);
                break;
            default:
                throw std::invalid_argument("BAC1 未知列类型");
        }
        block.columns.push_back(std::move(column));
    }
    if (reader.Remaining())
        throw std::invalid_argument("BAC1 块存在尾随字节");
    return block;
}
}  // namespace

std::size_t EncodedSize(const FastAcousticResult& result)
{
    return Prepare(result).size;
}

std::string Encode(const FastAcousticResult& result, std::size_t maxBytes)
{
    const auto prepared = Prepare(result);
    if (prepared.size > maxBytes)
        throw std::length_error("BAC1 完整结果超过发布额度");
    std::string bytes(prepared.size, '\0');
    Writer writer(&bytes);
    writer.Bytes("BAC1");
    writer.Scalar(Count(result.blocks.size()));
    for (std::size_t i = 0; i < result.blocks.size(); ++i) {
        writer.Scalar(static_cast<std::uint32_t>(result.blocks[i].type));
        writer.Scalar<std::uint32_t>(1);
        writer.Scalar<std::uint64_t>(prepared.lengths[i]);
    }
    for (std::size_t i = 0; i < result.blocks.size(); ++i)
        WriteBlock(writer, result.blocks[i], prepared.metadata[i]);
    if (writer.Position() != bytes.size())
        throw std::runtime_error("BAC1 编码长度不一致");
    return bytes;
}

FastAcousticResult Decode(std::string_view bytes)
{
    Reader reader(bytes);
    if (reader.Take(4) != "BAC1")
        throw std::invalid_argument("BAC1 魔数不匹配");
    const auto count = reader.Scalar<std::uint32_t>();
    if (count == 0 || count > reader.Remaining() / 16)
        throw std::invalid_argument("BAC1 块目录截断");
    std::vector<std::pair<FastAcousticBlockType, std::size_t>> directory;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto type = reader.Scalar<std::uint32_t>();
        const auto version = reader.Scalar<std::uint32_t>();
        const auto length = Size(reader.Scalar<std::uint64_t>());
        if (type < 1 || type > 9 || (i == 0 ? type != 1 : type == 1) || version != 1)
            throw std::invalid_argument("BAC1 未知块类型或版本");
        directory.emplace_back(static_cast<FastAcousticBlockType>(type), length);
    }
    FastAcousticResult result;
    for (const auto& entry : directory)
        result.blocks.push_back(ReadBlock(entry.first, reader.Take(entry.second)));
    if (reader.Remaining())
        throw std::invalid_argument("BAC1 存在尾随字节");
    result.numThreads = result.blocks.front().metadata.at("num_threads").get<std::uint32_t>();
    return result;
}
}  // namespace dcp::fast_acoustic_result

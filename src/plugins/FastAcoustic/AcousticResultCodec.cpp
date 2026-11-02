#include "AcousticResultCodec.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace dcp::fast_acoustic_result {
namespace {
void Require(bool valid, const char* message)
{
    if (!valid)
        throw std::invalid_argument(message);
}
std::size_t Multiply(std::uint64_t count, std::size_t width)
{
    if (count > kMaxResultBytes / width)
        throw std::length_error("声学数组字节数溢出或超额");
    return static_cast<std::size_t>(count) * width;
}
void Positive(std::uint32_t count)
{
    Require(
        count > 0 && count <= static_cast<std::uint32_t>(std::numeric_limits<int>::max()),
        "声学实际维度必须为原核可表示的正数"
    );
}
class Reader final
{
public:
    explicit Reader(std::string_view bytes)
        : m_bytes(bytes)
    {
    }
    template <typename TValue>
    TValue Read()
    {
        const auto value = ReadScalar<TValue>(m_bytes, m_position);
        m_position += sizeof(TValue);
        return value;
    }
    std::string_view Take(std::size_t count)
    {
        Require(count <= Remaining(), "声学结果正文截断");
        auto bytes = m_bytes.substr(m_position, count);
        m_position += count;
        return bytes;
    }
    std::size_t Position() const { return m_position; }
    std::size_t Remaining() const { return m_bytes.size() - m_position; }

private:
    std::string_view m_bytes;
    std::size_t m_position = 0;
};
std::uint32_t ReadEnds(Reader& reader, ResultPartView& part, std::size_t width)
{
    part.ends = reader.Take(Multiply(part.groupCount, sizeof(std::uint32_t)));
    std::uint32_t previous = 0;
    for (std::uint32_t i = 0; i < part.groupCount; ++i) {
        const auto end = ReadScalar<std::uint32_t>(part.ends, i * sizeof(std::uint32_t));
        Require(end >= previous, "声学分组终点必须单调");
        previous = end;
    }
    part.count = previous;
    part.values = reader.Take(Multiply(previous, width));
    return previous;
}
bool FiniteTlValues(std::string_view bytes)
{
    static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559);
    constexpr std::uint64_t kExponentMask = 0x7ff0000000000000ULL;
    bool finite = true;
    // Take 已证明 TL 正文恰好为 count * 8；这里不逐值重复做越界检查。
    // 只归约 IEEE754 指数字段，不改动任何科学位值，也不建立对齐假设或中间数组。
    for (std::size_t offset = 0; offset < bytes.size(); offset += sizeof(double)) {
        std::uint64_t bits;
        if constexpr (std::endian::native == std::endian::little) {
            std::memcpy(&bits, bytes.data() + offset, sizeof(bits));
        } else {
            bits = ReadScalar<std::uint64_t>(bytes, offset);
        }
        finite &= (bits & kExponentMask) != kExponentMask;
    }
    return finite;
}

void ReadBody(Reader& reader, ResultPartView& part, const RequestContext& context)
{
    const auto cells = static_cast<std::uint64_t>(context.depthCount) * context.rangeCount;
    if (part.kind == ResultKind::kSourceFields || part.kind == ResultKind::kArrayField ||
        part.kind == ResultKind::kArrayWeights) {
        part.status = static_cast<ResultStatus>(reader.Read<std::uint8_t>());
        Require(static_cast<unsigned>(part.status) <= 2, "声学可用性标记未知");
        if (part.status != ResultStatus::kAvailable)
            return;
    }
    switch (part.kind) {
        case ResultKind::kTl:
            part.count = cells;
            part.values = reader.Take(Multiply(cells, sizeof(double)));
            Require(FiniteTlValues(part.values), "声学TL含非有限数值");
            break;
        case ResultKind::kSourceFields: {
            part.sourceCount = reader.Read<std::uint32_t>();
            part.frequencyCount = reader.Read<std::uint32_t>();
            Positive(part.sourceCount);
            Positive(part.frequencyCount);
            Require(part.frequencyCount == context.frequencyCount, "声学源场频率数量与请求不一致");
            const auto fields = Multiply(part.sourceCount, part.frequencyCount);
            part.count = Multiply(fields, cells);
            part.values = reader.Take(Multiply(part.count, 2 * sizeof(float)));
            break;
        }
        case ResultKind::kArrayField:
            part.count = cells;
            part.values = reader.Take(Multiply(cells, 2 * sizeof(float)));
            break;
        case ResultKind::kBroadbandIntensity:
            part.count = cells;
            part.values = reader.Take(Multiply(cells, sizeof(float)));
            break;
        case ResultKind::kRays:
        case ResultKind::kEigenRays: {
            if (part.kind == ResultKind::kRays) {
                part.sourceCount = reader.Read<std::uint32_t>();
                Positive(part.sourceCount);
            }
            part.groupCount = reader.Read<std::uint32_t>();
            const auto width = part.kind == ResultKind::kRays ? kRayDescriptorBytes : sizeof(double);
            part.descriptors = reader.Take(Multiply(part.groupCount, width));
            for (std::uint32_t i = 0; i < part.groupCount; ++i) {
                double angle;
                if (part.kind == ResultKind::kRays) {
                    const auto descriptor = ReadRecord<RayDescriptorRecord>(part.descriptors, i * width);
                    Require(
                        descriptor.sourceIndex >= 0 &&
                            static_cast<std::uint32_t>(descriptor.sourceIndex) < part.sourceCount &&
                            descriptor.angleIndex >= 0,
                        "声线来源或发射角索引无效"
                    );
                    angle = descriptor.launchAngleDeg;
                } else {
                    angle = ReadScalar<double>(part.descriptors, i * width);
                }
                Require(std::isfinite(angle), "声线实际发射角非有限");
            }
            ReadEnds(reader, part, kRayPointBytes);
            break;
        }
        case ResultKind::kArrivals:
            part.sourceCount = reader.Read<std::uint32_t>();
            Positive(part.sourceCount);
            part.groupCount = static_cast<std::uint32_t>(Multiply(part.sourceCount, cells));
            ReadEnds(reader, part, kArrivalBytes);
            break;
        case ResultKind::kEvents:
        case ResultKind::kCollisions:
            part.groupCount = reader.Read<std::uint32_t>();
            ReadEnds(reader, part, part.kind == ResultKind::kEvents ? kEventBytes : kCollisionBytes);
            break;
        case ResultKind::kArrayWeights: {
            part.frequencyCount = reader.Read<std::uint32_t>();
            Positive(part.frequencyCount);
            Require(part.frequencyCount == context.frequencyCount, "阵元权重频率数量与请求不一致");
            Require(part.frequencyCount <= reader.Remaining() / sizeof(std::uint32_t), "阵元频率分组截断");
            for (std::uint32_t i = 0; i < part.frequencyCount; ++i) {
                const auto count = reader.Read<std::uint32_t>();
                part.count += count;
                reader.Take(Multiply(count, kArrayWeightBytes));
            }
            break;
        }
        case ResultKind::kCoordinates: {
            for (std::size_t i = 0; i < 5; ++i)
                part.coordinateCounts[i] = reader.Read<std::uint32_t>();
            part.coordinateCounts[5] = part.coordinateCounts[4];
            part.sourceCount = part.coordinateCounts[0];
            part.frequencyCount = part.coordinateCounts[4];
            Positive(part.sourceCount);
            Require(
                part.coordinateCounts[1] == context.depthCount && part.coordinateCounts[2] == context.rangeCount &&
                    part.frequencyCount == context.frequencyCount,
                "实际坐标维度与请求不一致"
            );
            for (auto count : part.coordinateCounts)
                part.count += count;
            part.values = reader.Take(Multiply(part.count, sizeof(double)));
            for (std::size_t i = 0; i < part.count; ++i)
                Require(std::isfinite(ReadScalar<double>(part.values, i * sizeof(double))), "实际坐标含非有限数值");
            break;
        }
    }
}
constexpr std::array<std::string_view, 13> kModes{
    "Coherent", "Incoherent", "SemiCoherent", "CoherentReverb", "IncoherentReverb", "SemiCoherentReverb", "Ray",
    "LightRay", "ReverbRay",  "HfmReverb",    "Arrivals",       "EigenRay",         "EigenArrivals"
};
constexpr std::array<std::string_view, 11> kKinds{"tl",         "source_fields",       "array_field",
                                                  "rays",       "eigen_rays",          "arrivals",
                                                  "events",     "broadband_intensity", "array_weights",
                                                  "collisions", "coordinates"};
}  // namespace
bool SupportsResult(RunMode mode, std::uint32_t frequencyCount, ResultKind kind) noexcept
{
    const auto id = static_cast<std::uint32_t>(mode);
    const bool field = id >= 1 && id <= 6;
    switch (kind) {
        case ResultKind::kTl:
            return field && frequencyCount == 1;
        case ResultKind::kSourceFields:
        case ResultKind::kArrayField:
        case ResultKind::kArrayWeights:
            return field;
        case ResultKind::kRays:
            return id >= 7 && id <= 10;
        case ResultKind::kEigenRays:
            return id == 12 || id == 13;
        case ResultKind::kArrivals:
            return id == 11 || id == 13;
        case ResultKind::kEvents:
            return (id >= 4 && id <= 6) || id == 9 || id == 10;
        case ResultKind::kBroadbandIntensity:
            return id >= 1 && id <= 3 && frequencyCount > 1;
        case ResultKind::kCollisions:
            return field && frequencyCount == 1;
        case ResultKind::kCoordinates:
            return id >= 1 && id <= 13;
    }
    return false;
}

RunMode ReadMode(std::string_view name)
{
    if (name == "LightweightRay")
        name = "LightRay";
    if (name == "HFMReverb")
        name = "HfmReverb";
    if (name == "EigenRayArrivals" || name == "ArrivalsEigenRay")
        name = "EigenArrivals";
    for (std::size_t i = 0; i < kModes.size(); ++i)
        if (kModes[i] == name)
            return static_cast<RunMode>(i + 1);
    throw std::invalid_argument("Bellhop运行模式尚未接入");
}
std::string_view ModeName(RunMode mode)
{
    const auto index = static_cast<std::size_t>(mode);
    Require(index > 0 && index <= kModes.size(), "声学运行模式未知");
    return kModes[index - 1];
}
ResultKind ReadKind(std::string_view name)
{
    for (std::size_t i = 0; i < kKinds.size(); ++i)
        if (kKinds[i] == name)
            return static_cast<ResultKind>(i + 1);
    throw std::invalid_argument("ResultParts包含未知结果");
}
std::string_view KindName(ResultKind kind)
{
    const auto index = static_cast<std::size_t>(kind);
    Require(index > 0 && index <= kKinds.size(), "声学结果类型未知");
    return kKinds[index - 1];
}
std::vector<ResultKind> DefaultParts(RunMode mode, std::uint32_t frequencyCount)
{
    const auto id = static_cast<unsigned>(mode);
    if (id >= 1 && id <= 3)
        return {frequencyCount > 1 ? ResultKind::kBroadbandIntensity : ResultKind::kTl};
    if (id >= 4 && id <= 6)
        return {ResultKind::kTl, ResultKind::kEvents};
    if (id == 7 || id == 8)
        return {ResultKind::kRays};
    if (id == 9 || id == 10)
        return {ResultKind::kEvents};
    if (id == 11)
        return {ResultKind::kArrivals};
    if (id == 12)
        return {ResultKind::kEigenRays};
    if (id == 13)
        return {ResultKind::kEigenRays, ResultKind::kArrivals};
    throw std::invalid_argument("声学运行模式未知");
}
void ValidateContext(const RequestContext& context)
{
    static_cast<void>(ModeName(context.mode));
    Positive(context.depthCount);
    Positive(context.rangeCount);
    Positive(context.frequencyCount);
    Require(context.frequencyCount == 1 || static_cast<unsigned>(context.mode) <= 3, "该模式不支持多频结果");
    Require(!context.parts.empty() && context.parts.size() <= kKinds.size(), "结果选择为空或过大");
    std::uint16_t previousKindId = 0;
    for (auto kind : context.parts) {
        const auto kindId = static_cast<std::uint16_t>(kind);
        Require(
            kindId > previousKindId && SupportsResult(context.mode, context.frequencyCount, kind),
            "结果选择重复、无序或模式不支持"
        );
        previousKindId = kindId;
    }
}

const ResultPartView* ResultView::Find(ResultKind kind) const noexcept
{
    for (const auto& part : parts)
        if (part.kind == kind)
            return &part;
    return nullptr;
}
ResultView Decode(std::string_view bytes, const RequestContext& context)
{
    ValidateContext(context);
    Require(bytes.size() <= kMaxResultBytes, "声学结果超过256MiB");
    Reader reader(bytes);
    ResultView result{context, {}};
    result.parts.reserve(context.parts.size());
    std::optional<std::uint32_t> actualSources;
    for (auto kind : context.parts) {
        const auto begin = reader.Position();
        ResultPartView part;
        part.kind = kind;
        ReadBody(reader, part, context);
        part.body = bytes.substr(begin, reader.Position() - begin);
        if (part.sourceCount) {
            Require(!actualSources || *actualSources == part.sourceCount, "同次结果的实际声源数量不一致");
            actualSources = part.sourceCount;
        }
        result.parts.push_back(part);
    }
    Require(reader.Remaining() == 0, "声学结果存在尾随字节");
    return result;
}
ResultWriter::ResultWriter(std::size_t totalBytes, std::size_t maxBytes)
    : m_totalBytes(totalBytes)
{
    if (totalBytes > std::min(maxBytes, kMaxResultBytes))
        throw std::length_error("声学完整结果超过额度");
    m_bytes.reserve(totalBytes);
}
void ResultWriter::Append(std::string_view bytes)
{
    if (m_finished || bytes.size() > m_totalBytes - m_bytes.size())
        throw std::length_error("声学结果写出长度超额");
    if (!bytes.empty())
        m_bytes.append(bytes.data(), bytes.size());
}
std::string ResultWriter::Finish()
{
    if (m_finished || m_bytes.size() != m_totalBytes)
        throw std::logic_error("声学结果尚未完整写出");
    m_finished = true;
    return std::move(m_bytes);
}
}  // namespace dcp::fast_acoustic_result

#include "AcousticResultFormat.h"

#include <array>
#include <limits>
#include <stdexcept>

namespace fast_acoustic_result {
namespace {
void Require(bool valid, const char* message)
{
    if (!valid)
        throw std::invalid_argument(message);
}
void Positive(std::uint32_t count)
{
    Require(
        count > 0 && count <= static_cast<std::uint32_t>(std::numeric_limits<int>::max()),
        "声学实际维度必须为原核可表示的正数"
    );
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

}  // namespace fast_acoustic_result

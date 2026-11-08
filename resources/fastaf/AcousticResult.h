#ifndef DCP_FAST_ACOUSTIC_RESULT_H
#define DCP_FAST_ACOUSTIC_RESULT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace fast_acoustic_result {
static_assert(sizeof(float) == 4 && sizeof(double) == 8);
static_assert(std::numeric_limits<float>::is_iec559 && std::numeric_limits<double>::is_iec559);
inline constexpr std::size_t kMaxResultBytes = 256 * 1024 * 1024;
enum class ResultKind : std::uint16_t
{
    kTl = 1,
    kSourceFields = 2,
    kArrayField = 3,
    kRays = 4,
    kEigenRays = 5,
    kArrivals = 6,
    kEvents = 7,
    kBroadbandIntensity = 8,
    kArrayWeights = 9,
    kCollisions = 10,
    kCoordinates = 11,
};

enum class RunMode : std::uint32_t
{
    kCoherent = 1,
    kIncoherent = 2,
    kSemiCoherent = 3,
    kCoherentReverb = 4,
    kIncoherentReverb = 5,
    kSemiCoherentReverb = 6,
    kRay = 7,
    kLightRay = 8,
    kReverbRay = 9,
    kHfmReverb = 10,
    kArrivals = 11,
    kEigenRay = 12,
    kEigenArrivals = 13,
};

enum class ResultStatus : std::uint8_t
{
    kAvailable = 0,
    kNotComputed = 1,
    kNotRetained = 2
};

inline constexpr std::array<std::string_view, 13> kModes{
    "Coherent", "Incoherent", "SemiCoherent", "CoherentReverb", "IncoherentReverb", "SemiCoherentReverb", "Ray",
    "LightRay", "ReverbRay",  "HfmReverb",    "Arrivals",       "EigenRay",         "EigenArrivals"
};
inline constexpr std::array<std::string_view, 11> kKinds{"tl",         "source_fields",       "array_field",
                                                         "rays",       "eigen_rays",          "arrivals",
                                                         "events",     "broadband_intensity", "array_weights",
                                                         "collisions", "coordinates"};

inline bool SupportsResult(RunMode mode, std::uint32_t frequencyCount, ResultKind kind) noexcept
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

inline RunMode ReadMode(std::string_view name)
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
inline std::string_view ModeName(RunMode mode)
{
    const auto index = static_cast<std::size_t>(mode);
    if (index == 0 || index > kModes.size())
        throw std::invalid_argument("声学运行模式未知");
    return kModes[index - 1];
}
inline ResultKind ReadKind(std::string_view name)
{
    for (std::size_t i = 0; i < kKinds.size(); ++i)
        if (kKinds[i] == name)
            return static_cast<ResultKind>(i + 1);
    throw std::invalid_argument("ResultParts包含未知结果");
}
inline std::string_view KindName(ResultKind kind)
{
    const auto index = static_cast<std::size_t>(kind);
    if (index == 0 || index > kKinds.size())
        throw std::invalid_argument("声学结果类型未知");
    return kKinds[index - 1];
}
inline std::vector<ResultKind> DefaultParts(RunMode mode, std::uint32_t frequencyCount)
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

}  // namespace fast_acoustic_result
#endif

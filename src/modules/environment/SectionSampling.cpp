
#include "SectionSampling.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace dcp::environment {
namespace {
constexpr double kLegacyPi = 3.1415926;
constexpr double kPi = 3.14159265358979323846;
constexpr double kEarthRadiusM = 6378137.0;
constexpr double kFlattening = 1.0 / 298.257223563;
constexpr double kLabelMetresPerDegree = 111120.0;

// 与原 get_distance 的 WGS84 Andoyer 距离保持相同公式；仅需同经度的一度子午线段。
double MeridianDistance(double latitudeDeg)
{
    const double latitude1 = latitudeDeg * kPi / 180.0;
    const double latitude2 = (latitudeDeg + 1.0) * kPi / 180.0;
    const double sin1 = std::sin(latitude1);
    const double sin2 = std::sin(latitude2);
    const double cosine = std::clamp(sin1 * sin2 + std::cos(latitude1) * std::cos(latitude2), -1.0, 1.0);
    const double distance = std::acos(cosine);
    const double sine = std::sin(distance);
    const double difference = sin1 - sin2;
    const double sum = sin1 + sin2;
    const double first = (distance + 3.0 * sine) / (1.0 - cosine);
    const double second = (distance - 3.0 * sine) / (1.0 + cosine);
    return kEarthRadiusM * (distance - kFlattening / 4.0 * (first * difference * difference + second * sum * sum));
}

std::pair<double, double> Destination(const GeographicSection& section, double rangeM)
{
    const double latitude = section.latitudeDeg * kLegacyPi / 180.0;
    const double angle = std::remainder(section.bearingDeg, 360.0) * kLegacyPi / 180.0;
    const double arc = rangeM / kEarthRadiusM;
    const double outputLatitude =
        std::asin(std::clamp(
            std::sin(latitude) * std::cos(arc) + std::cos(latitude) * std::sin(arc) * std::cos(angle), -1.0, 1.0
        )) *
        180.0 / kLegacyPi;
    double outputLongitude = section.longitudeDeg;
    if (rangeM >= 0.1) {
        outputLongitude = (section.longitudeDeg * kLegacyPi / 180.0 +
                           std::atan2(
                               std::sin(arc) * std::sin(angle),
                               std::cos(latitude) * std::cos(arc) - std::sin(latitude) * std::sin(arc) * std::cos(angle)
                           )) *
                          180.0 / kLegacyPi;
    }
    outputLongitude = std::remainder(outputLongitude, 360.0);
    return {outputLongitude, outputLatitude};
}

std::optional<std::size_t> FindIndex(const std::vector<double>& axis, double value, bool longitude, SamplingRule rule)
{
    if (!std::isfinite(value)) {
        return std::nullopt;
    }
    const bool ascending = axis.front() < axis.back();
    const double minimum = std::min(axis.front(), axis.back());
    const double maximum = std::max(axis.front(), axis.back());
    const double spacing = (maximum - minimum) / static_cast<double>(axis.size() - 1);
    const bool cyclic = longitude && maximum - minimum + spacing >= 360.0 - 1e-6;
    if (longitude) {
        value += 360.0 * std::floor((minimum + 180.0 - value) / 360.0);
        if (cyclic && value < minimum - spacing / 2.0) {
            value += 360.0;
        }
    }
    if (rule == SamplingRule::kGlobalFast) {
        if ((!cyclic && (value < std::floor(minimum) || value > std::ceil(maximum))) ||
            (!longitude && (value <= std::floor(minimum) || value >= std::ceil(maximum)))) {
            return std::nullopt;
        }
        const double resolution = (maximum - minimum) / static_cast<double>(axis.size());
        const double position = std::round(std::abs(value - minimum) / resolution);
        if (!std::isfinite(position) || position < 0.0) {
            return std::nullopt;
        }
        const auto index = std::min(
            static_cast<std::size_t>(std::min(position, static_cast<double>(axis.size() - 1))), axis.size() - 1
        );
        return ascending ? index : axis.size() - 1 - index;
    }
    if (!cyclic && (value < minimum || value > maximum)) {
        return std::nullopt;
    }
    if (cyclic && (value < minimum || value > maximum)) {
        if (std::abs(value - minimum) <= std::abs(value - maximum)) {
            return ascending ? 0 : axis.size() - 1;
        }
        return ascending ? axis.size() - 1 : 0;
    }
    auto found = axis.end();
    if (ascending) {
        found = std::lower_bound(axis.begin(), axis.end(), value);
    } else {
        found = std::lower_bound(axis.begin(), axis.end(), value, std::greater<double>{});
    }
    if (found == axis.begin()) {
        return 0;
    }
    if (found == axis.end()) {
        return axis.size() - 1;
    }
    const auto index = static_cast<std::size_t>(found - axis.begin());
    if (std::abs(axis[index - 1] - value) < std::abs(axis[index] - value)) {
        return index - 1;
    }
    return index;
}
}  // namespace

std::variant<GeographicSamples, EnvironmentReadFailure> SampleSection(
    const DatasetInfo& info, const GeographicSection& section, SamplingRule rule, std::size_t maxSamples
)
{
    if (info.longitudeDeg.size() < 2 || info.latitudeDeg.size() < 2 || maxSamples == 0 ||
        !std::isfinite(section.longitudeDeg) || std::abs(section.longitudeDeg) > 360.0 ||
        !std::isfinite(section.latitudeDeg) || std::abs(section.latitudeDeg) > 90.0 ||
        !std::isfinite(section.bearingDeg) || !std::isfinite(section.maxRangeM) || section.maxRangeM < 0.0 ||
        section.maxRangeM > 10000000.0 || (rule != SamplingRule::kNearest && rule != SamplingRule::kGlobalFast)) {
        return EnvironmentReadFailure{EnvironmentReadCode::kInvalidInput, "断面坐标、范围或采样配置无效"};
    }
    const double span = std::abs(info.latitudeDeg.back() - info.latitudeDeg.front());
    double labelStep = span / static_cast<double>(info.latitudeDeg.size() - 1) * kLabelMetresPerDegree;
    double geographicStep = labelStep;
    double count = std::ceil(section.maxRangeM / labelStep) + 1.0;
    if (rule == SamplingRule::kGlobalFast) {
        const double resolution = span / static_cast<double>(info.latitudeDeg.size());
        labelStep = resolution * kLabelMetresPerDegree;
        geographicStep = resolution * MeridianDistance(section.latitudeDeg);
        // 同时覆盖标注距离和实际正算距离；不借用北向终点估算任意方位点数。
        count = std::ceil(section.maxRangeM / std::min(labelStep, geographicStep)) + 1.0;
    }
    if (!std::isfinite(count) || count < 1.0 || count > static_cast<double>(maxSamples) ||
        !std::isfinite(geographicStep) || geographicStep <= 0.0) {
        return EnvironmentReadFailure{EnvironmentReadCode::kCapacity, "断面采样点数或极区采样范围超出支持边界"};
    }
    const auto size = static_cast<std::size_t>(count);
    GeographicSamples result;
    result.rangeM.reserve(size);
    result.latitudeIndices.reserve(size);
    result.longitudeIndices.reserve(size);
    for (std::size_t index = 0; index < size; ++index) {
        double labelledRange = static_cast<double>(index) * labelStep;
        double geographicRange = static_cast<double>(index) * geographicStep;
        if (rule == SamplingRule::kNearest && size > 1) {
            labelledRange = section.maxRangeM * static_cast<double>(index) / static_cast<double>(size - 1);
            geographicRange = labelledRange;
        }
        const auto [longitude, latitude] = Destination(section, geographicRange);
        const auto longitudeIndex = FindIndex(info.longitudeDeg, longitude, true, rule);
        const auto latitudeIndex = FindIndex(info.latitudeDeg, latitude, false, rule);
        if (!longitudeIndex || !latitudeIndex) {
            return EnvironmentReadFailure{EnvironmentReadCode::kOutsideCoverage, "断面采样点超出所选数据集覆盖范围"};
        }
        result.rangeM.push_back(labelledRange);
        result.longitudeIndices.push_back(*longitudeIndex);
        result.latitudeIndices.push_back(*latitudeIndex);
    }
    return result;
}
}  // namespace dcp::environment

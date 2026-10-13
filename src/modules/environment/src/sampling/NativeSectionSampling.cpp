#include "NativeSectionSampling.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace dcp::environment::detail {
namespace {
constexpr double kLegacyPi = 3.1415926;
constexpr double kPi = 3.14159265358979323846;
constexpr double kEarthRadius = 6378.137;               // 原 Geo 球面正算半径，单位 km。
constexpr double kEarthMajorAxis = 6378137.0;           // WGS84 长半轴，单位米。
constexpr double kEarthMinorAxis = 6356752.3142451793;  // 原 Boost 默认 WGS84 短半轴，单位米。
constexpr double kFlattening = (kEarthMajorAxis - kEarthMinorAxis) / kEarthMajorAxis;
constexpr double kRadiansPerDegree = kPi / 180.0;

// 原 get_distance 的 Boost geographic 策略在同经度先走 meridian_inverse<Order=1>，不进入 Andoyer。
// 保留度到弧度的预计算系数、WGS84 扁率与一阶子午线弧长分组，避免轴和位置的末位漂移。
double MeridianDistance(double latitude)
{
    const double latitude1 = latitude * kRadiansPerDegree;
    const double latitude2 = (latitude + 1.0) * kRadiansPerDegree;
    const double thirdFlattening = kFlattening / (2.0 - kFlattening);
    const double scale = kEarthMajorAxis / (1.0 + thirdFlattening);
    const double secondHarmonic = -1.5 * thirdFlattening;
    const auto arc = [scale, secondHarmonic](double angle) {
        return scale * (angle + secondHarmonic * std::sin(2.0 * angle));
    };
    return std::abs(arc(latitude2) - arc(latitude1));
}

std::pair<double, double> Destination(double longitude, double latitude, double distance, double bearing)
{
    const double phi = latitude * kLegacyPi / 180.0;
    const double angle = bearing * kLegacyPi / 180.0;
    const double arc = distance / kEarthRadius;
    const double outputLatitude =
        std::asin(std::sin(phi) * std::cos(arc) + std::cos(phi) * std::sin(arc) * std::cos(angle)) * 180.0 / kLegacyPi;
    double outputLongitude = longitude;
    if (distance >= 1e-4) {
        outputLongitude = (longitude * kLegacyPi / 180.0 +
                           std::atan2(
                               std::sin(arc) * std::sin(angle),
                               std::cos(phi) * std::cos(arc) - std::sin(phi) * std::sin(arc) * std::cos(angle)
                           )) *
                          180.0 / kLegacyPi;
        if (outputLongitude > 180.0) {
            outputLongitude -= 360.0;
        } else if (outputLongitude <= -180.0) {
            outputLongitude += 360.0;
        }
    }
    return {outputLongitude, outputLatitude};
}
}  // namespace

std::variant<NativeSamplingShape, EnvironmentReadFailure> ChooseNativeSampling(
    const DatasetInfo& info, double longitude, double latitude, double queryDistance, std::size_t maxSamples
)
{
    const double resolution =
        (info.latitude.back() - info.latitude.front()) / static_cast<double>(info.latitude.size());
    const double northLatitude = Destination(longitude, latitude, queryDistance, 0.0).second;
    const double count = std::ceil((northLatitude - latitude) / resolution) + 1.0;
    if (!std::isfinite(count) || count < 2.0 || count > static_cast<double>(maxSamples)) {
        return EnvironmentReadFailure{EnvironmentReadCode::kCapacity, "原完整断面采样点数超出规划上限"};
    }
    const double distance = (count - 1.0) * resolution * (MeridianDistance(latitude) / 1000.0);
    if (!std::isfinite(distance) || distance <= 0.0) {
        return EnvironmentReadFailure{EnvironmentReadCode::kInvalidInput, "原断面地理距离无效"};
    }
    return NativeSamplingShape{static_cast<std::size_t>(count), distance, resolution};
}

NativeSectionSampling SampleNativeSection(
    const DatasetInfo& info, double longitude, double latitude, double bearing, const NativeSamplingShape& shape
)
{
    NativeSectionSampling result;
    result.geographicDistance = shape.queryDistance * 1000.0;
    result.labelRange.reserve(shape.pointCount);
    result.geographicRange.reserve(shape.pointCount);
    result.longitude.reserve(shape.pointCount);
    result.latitude.reserve(shape.pointCount);
    result.longitudeIndices.reserve(shape.pointCount);
    result.latitudeIndices.reserve(shape.pointCount);
    const double resolutionLatitude =
        (info.latitude.back() - info.latitude.front()) / static_cast<double>(info.latitude.size());
    const double resolutionLongitude =
        (info.longitude.back() - info.longitude.front()) / static_cast<double>(info.longitude.size());
    for (std::size_t point = 0; point < shape.pointCount; ++point) {
        const double distance = shape.queryDistance / static_cast<double>(shape.pointCount - 1) * point;
        auto [pointLongitude, pointLatitude] = Destination(longitude, latitude, distance, bearing);
        // 与原 changeLonLatSpan 一致；不把接缝修正或方位归一化混入原格式读取。
        if (info.longitude.front() >= 0.0 && info.longitude.back() > 180.0) {
            pointLongitude += 360.0;
            if (pointLongitude > 360.0) {
                pointLongitude -= 360.0;
            }
        }
        if (info.latitude.front() >= 0.0 && info.latitude.back() > 90.0) {
            pointLatitude += 90.0;
        }
        std::ptrdiff_t latitudeIndex = -1;
        std::ptrdiff_t longitudeIndex = -1;
        if (pointLatitude > std::floor(info.latitude.front()) && pointLatitude < std::ceil(info.latitude.back()) &&
            pointLongitude >= std::floor(info.longitude.front()) &&
            pointLongitude <= std::ceil(info.longitude.back())) {
            latitudeIndex = static_cast<std::ptrdiff_t>(std::min(
                std::round(std::abs(pointLatitude - info.latitude.front()) / resolutionLatitude),
                static_cast<double>(info.latitude.size() - 1)
            ));
            longitudeIndex = static_cast<std::ptrdiff_t>(std::min(
                std::round(std::abs(pointLongitude - info.longitude.front()) / resolutionLongitude),
                static_cast<double>(info.longitude.size() - 1)
            ));
        }
        result.labelRange.push_back(shape.labelResolution * 60.0 * 1.852 * point * 1000.0);
        result.geographicRange.push_back(distance * 1000.0);
        result.longitude.push_back(pointLongitude);
        result.latitude.push_back(pointLatitude);
        result.longitudeIndices.push_back(longitudeIndex);
        result.latitudeIndices.push_back(latitudeIndex);
    }
    return result;
}
bool NativeSectionCovered(
    const DatasetInfo& info, double longitude, double latitude, double bearing, const NativeSamplingShape& shape
)
{
    for (std::size_t point = 0; point < shape.pointCount; ++point) {
        const double distance = shape.queryDistance / static_cast<double>(shape.pointCount - 1) * point;
        auto [pointLongitude, pointLatitude] = Destination(longitude, latitude, distance, bearing);
        if (info.longitude.front() >= 0.0 && info.longitude.back() > 180.0) {
            pointLongitude += 360.0;
            if (pointLongitude > 360.0) {
                pointLongitude -= 360.0;
            }
        }
        if (info.latitude.front() >= 0.0 && info.latitude.back() > 90.0) {
            pointLatitude += 90.0;
        }
        if (!(pointLatitude > std::floor(info.latitude.front()) && pointLatitude < std::ceil(info.latitude.back()) &&
              pointLongitude >= std::floor(info.longitude.front()) &&
              pointLongitude <= std::ceil(info.longitude.back()))) {
            return false;
        }
    }
    return true;
}
}  // namespace dcp::environment::detail

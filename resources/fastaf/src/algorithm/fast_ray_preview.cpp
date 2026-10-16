#include "fast_ray_preview.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <stdexcept>

namespace {

constexpr double kPi = 3.14159265358979323846;

double DegToRad(double deg)
{
    return deg * kPi / 180.0;
}

double Clamp(double value, double low, double high)
{
    return std::max(low, std::min(high, value));
}

void ValidateProfile(
    const std::vector<double> &depth_m,
    const std::vector<double> &sound_speed_mps)
{
    if (depth_m.size() != sound_speed_mps.size() || depth_m.size() < 2) {
        throw std::invalid_argument("Invalid sound speed profile for ray preview.");
    }

    for (size_t i = 0; i < depth_m.size(); ++i) {
        if (!std::isfinite(depth_m[i]) || !std::isfinite(sound_speed_mps[i]) ||
            depth_m[i] < 0.0 || sound_speed_mps[i] <= 0.0) {
            throw std::invalid_argument("Sound speed profile contains invalid values.");
        }
        if (i > 0 && depth_m[i] <= depth_m[i - 1]) {
            throw std::invalid_argument("Sound speed profile depths must be strictly increasing.");
        }
    }
}

double InterpolateSoundSpeed(
    const std::vector<double> &depth_m,
    const std::vector<double> &sound_speed_mps,
    double z)
{
    if (z <= depth_m.front()) {
        return sound_speed_mps.front();
    }
    if (z >= depth_m.back()) {
        return sound_speed_mps.back();
    }

    auto upper = std::upper_bound(depth_m.begin(), depth_m.end(), z);
    const size_t i = static_cast<size_t>(std::distance(depth_m.begin(), upper));
    const double z0 = depth_m[i - 1];
    const double z1 = depth_m[i];
    const double c0 = sound_speed_mps[i - 1];
    const double c1 = sound_speed_mps[i];
    const double t = (z - z0) / (z1 - z0);
    return c0 + t * (c1 - c0);
}

std::vector<double> BuildAngles(const FastRayPreviewOptions &options)
{
    const int n = std::max(1, options.num_rays);
    std::vector<double> angles;
    angles.reserve(static_cast<size_t>(n));

    if (n == 1) {
        angles.push_back(0.5 * (options.angle_min_deg + options.angle_max_deg));
        return angles;
    }

    for (int i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(n - 1);
        angles.push_back(options.angle_min_deg +
                         t * (options.angle_max_deg - options.angle_min_deg));
    }
    return angles;
}

FastRayPreviewRay TraceOneRay(
    const std::vector<double> &depth_m,
    const std::vector<double> &sound_speed_mps,
    const FastRayPreviewOptions &options,
    double angle_deg)
{
    FastRayPreviewRay ray;
    ray.angle_deg = angle_deg;

    const double water_depth = std::max(1.0, options.water_depth_m);
    double range_m = 0.0;
    double z = Clamp(options.source_depth_m, 0.0, water_depth);

    const double c0 = InterpolateSoundSpeed(depth_m, sound_speed_mps, z);
    const double alpha0 = DegToRad(angle_deg);
    const double p = std::cos(alpha0) / c0;
    double vertical_sign = angle_deg >= 0.0 ? 1.0 : -1.0;

    const double step_m = std::max(1.0, options.step_m);
    const double max_range_m = std::max(0.0, options.max_range_km * 1000.0);
    const int stride = std::max(1, options.point_stride);
    const int max_points = std::max(2, options.max_points_per_ray);

    ray.range_km.reserve(static_cast<size_t>(max_points / stride + 1));
    ray.depth_m.reserve(static_cast<size_t>(max_points / stride + 1));

    for (int step = 0; step < max_points && range_m <= max_range_m; ++step) {
        if (step % stride == 0) {
            ray.range_km.push_back(static_cast<float>(range_m / 1000.0));
            ray.depth_m.push_back(static_cast<float>(z));
        }

        const double c = InterpolateSoundSpeed(depth_m, sound_speed_mps, z);
        double cos_alpha = p * c;
        if (cos_alpha >= 1.0) {
            cos_alpha = 1.0;
            vertical_sign *= -1.0;
        }
        cos_alpha = Clamp(cos_alpha, 0.0, 1.0);

        const double sin_alpha =
            vertical_sign * std::sqrt(std::max(0.0, 1.0 - cos_alpha * cos_alpha));

        range_m += step_m * cos_alpha;
        z += step_m * sin_alpha;

        if (z < 0.0) {
            if (!options.reflect_surface) {
                break;
            }
            z = -z;
            vertical_sign *= -1.0;
        }

        if (z > water_depth) {
            if (!options.reflect_bottom) {
                break;
            }
            z = 2.0 * water_depth - z;
            vertical_sign *= -1.0;
        }
    }

    return ray;
}

} // namespace

FastRayPreviewResult CalculateFastRayPreview(
    const std::vector<double> &depth_m,
    const std::vector<double> &sound_speed_mps,
    const FastRayPreviewOptions &options)
{
    ValidateProfile(depth_m, sound_speed_mps);

    FastRayPreviewOptions fixed = options;
    if (fixed.water_depth_m <= 0.0) {
        fixed.water_depth_m = depth_m.back();
    }
    if (fixed.source_depth_m < 0.0) {
        fixed.source_depth_m = std::min(100.0, fixed.water_depth_m);
    }
    fixed.source_depth_m = Clamp(fixed.source_depth_m, 0.0, fixed.water_depth_m);

    FastRayPreviewResult result;
    result.source_depth_m = fixed.source_depth_m;
    result.water_depth_m = fixed.water_depth_m;
    result.max_range_km = fixed.max_range_km;

    for (const double angle : BuildAngles(fixed)) {
        result.rays.push_back(TraceOneRay(depth_m, sound_speed_mps, fixed, angle));
    }

    return result;
}

void WriteFastRayPreviewText(
    const FastRayPreviewResult &result,
    const std::string &output_path)
{
    std::ofstream file(output_path);
    if (!file.is_open()) {
        throw std::runtime_error("Cannot open fast ray preview output: " + output_path);
    }

    const int center_index = static_cast<int>(result.rays.size() / 2);
    for (size_t ray_index = 0; ray_index < result.rays.size(); ++ray_index) {
        const auto &ray = result.rays[ray_index];
        // 沿用普通声线前端协议：相对声线编号和段类型作为首行，随后每行仅写
        // x(km)/y(m)，最后以分号结束本根声线。这样前端无需新增解析接口。
        file << static_cast<int>(ray_index) - center_index << " 0\n";
        const size_t count = std::min(ray.range_km.size(), ray.depth_m.size());
        for (size_t i = 0; i < count; ++i) {
            if (ray.range_km[i] < 0.0F || ray.depth_m[i] < 0.0F ||
                ray.range_km[i] > 10000.0F) {
                continue;
            }
            file << std::fixed << std::setprecision(4)
                 << ray.range_km[i] << ' ' << ray.depth_m[i] << '\n';
        }
        file << ";\n";
    }
}

#include "ray_region_analyzer.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace
{

struct RayPoint
{
    int ray_id = -1;
    int step_index = -1;
    int source_index = -1;
    int angle_index = -1;
    double frequency_hz = 0.0;
    double launch_angle_deg = 0.0;
    std::string ray_class;
    std::string event_type;
    double range_km = 0.0;
    double depth_m = 0.0;
    double tangent_r = 0.0;
    double tangent_z = 0.0;
    double ray_angle_deg = 0.0;
    int vertical_direction = 0;
    int top_bounces = 0;
    int bottom_bounces = 0;
    int turn_count = 0;
    int is_water_turn = 0;
    double amp = 1.0;
    double q_r = 0.0;
    double q_z = 0.0;
};

struct RaySummary
{
    int ray_id = -1;
    std::string ray_class;
    double launch_angle_deg = 0.0;
    double max_range_km = 0.0;
    double min_depth_m = 0.0;
    double max_depth_m = 0.0;
    int top_bounces = 0;
    int bottom_bounces = 0;
    int total_turn_count = 0;
    int point_count = 0;
};

struct Crossing
{
    int ray_id = -1;
    int angle_index = -1;
    double launch_angle_deg = 0.0;
    double range_km = 0.0;
    double amp = 1.0;
    double energy = 1.0;
    double q_abs = 0.0;
    double normalized_effective_amp =
        std::numeric_limits<double>::quiet_NaN();
    int vertical_direction = 0;
    int top_bounces = 0;
    int bottom_bounces = 0;
    int turn_count = 0;
};

using RayMap = std::map<int, std::vector<RayPoint>>;

std::vector<std::string> split_csv(const std::string& line)
{
    std::vector<std::string> fields;
    std::string field;
    std::stringstream stream(line);
    while (std::getline(stream, field, ','))
    {
        fields.push_back(field);
    }
    return fields;
}

std::unordered_map<std::string, size_t> make_header(const std::string& line)
{
    std::unordered_map<std::string, size_t> header;
    const auto fields = split_csv(line);
    for (size_t i = 0; i < fields.size(); ++i)
    {
        header[fields[i]] = i;
    }
    return header;
}

bool has_field(
    const std::unordered_map<std::string, size_t>& header,
    const std::string& name)
{
    return header.find(name) != header.end();
}

std::string get_string(
    const std::vector<std::string>& row,
    const std::unordered_map<std::string, size_t>& header,
    const std::string& name,
    const std::string& default_value = "")
{
    const auto it = header.find(name);
    if (it == header.end() || it->second >= row.size())
    {
        return default_value;
    }
    return row[it->second];
}

double get_double(
    const std::vector<std::string>& row,
    const std::unordered_map<std::string, size_t>& header,
    const std::string& name,
    double default_value = 0.0)
{
    const std::string text = get_string(row, header, name, "");
    return text.empty() ? default_value : std::stod(text);
}

int get_int(
    const std::vector<std::string>& row,
    const std::unordered_map<std::string, size_t>& header,
    const std::string& name,
    int default_value = 0)
{
    const std::string text = get_string(row, header, name, "");
    return text.empty() ? default_value : std::stoi(text);
}

std::string json_escape(const std::string& text)
{
    std::ostringstream out;
    for (char c : text)
    {
        switch (c)
        {
        case '"': out << "\\\""; break;
        case '\\': out << "\\\\"; break;
        case '\b': out << "\\b"; break;
        case '\f': out << "\\f"; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default:
            out << c;
            break;
        }
    }
    return out.str();
}

RayMap read_acoustic_feature_csv(const std::string& path)
{
    std::ifstream file(path);
    if (!file)
    {
        throw std::runtime_error("Cannot open acoustic feature csv: " + path);
    }

    std::string line;
    if (!std::getline(file, line))
    {
        throw std::runtime_error("Acoustic feature csv is empty: " + path);
    }

    const auto header = make_header(line);
    const bool has_range_km = has_field(header, "range_km");

    RayMap rays;
    while (std::getline(file, line))
    {
        if (line.empty())
        {
            continue;
        }

        const auto row = split_csv(line);
        RayPoint point;
        point.ray_id = get_int(row, header, "ray_id", -1);
        point.step_index = get_int(row, header, "step_index", -1);
        point.source_index = get_int(row, header, "source_index", -1);
        point.angle_index = get_int(row, header, "angle_index", -1);
        point.frequency_hz = get_double(row, header, "frequency_hz", 0.0);
        point.launch_angle_deg =
            get_double(row, header, "launch_angle_deg", 0.0);
        point.ray_class = get_string(row, header, "ray_class", "");
        point.event_type = get_string(row, header, "event_type", "");
        point.range_km = has_range_km
            ? get_double(row, header, "range_km", 0.0)
            : get_double(row, header, "range_m", 0.0) / 1000.0;
        point.depth_m = get_double(row, header, "depth_m", 0.0);
        point.tangent_r = get_double(row, header, "tangent_r", 0.0);
        point.tangent_z = get_double(row, header, "tangent_z", 0.0);
        point.ray_angle_deg = get_double(row, header, "ray_angle_deg", 0.0);
        point.vertical_direction =
            get_int(row, header, "vertical_direction", 0);
        point.top_bounces = get_int(row, header, "num_top_bnc", 0);
        point.bottom_bounces = get_int(row, header, "num_bot_bnc", 0);
        point.turn_count = get_int(row, header, "turn_count", 0);
        point.is_water_turn = get_int(row, header, "is_water_turn", 0);
        point.amp = get_double(row, header, "amp", 1.0);
        point.q_r = get_double(row, header, "q_r", 0.0);
        point.q_z = get_double(row, header, "q_z", 0.0);

        if (point.ray_id >= 0 && std::isfinite(point.range_km) &&
            std::isfinite(point.depth_m))
        {
            rays[point.ray_id].push_back(point);
        }
    }

    for (auto& item : rays)
    {
        std::sort(item.second.begin(), item.second.end(),
            [](const RayPoint& a, const RayPoint& b) {
                return a.step_index < b.step_index;
            });
    }
    return rays;
}

RayMap make_ray_map_from_points(
    const std::vector<AcousticFeatureRayPoint>& points)
{
    RayMap rays;
    for (const auto& src : points)
    {
        if (src.ray_id < 0 || !std::isfinite(src.range_km) ||
            !std::isfinite(src.depth_m))
        {
            continue;
        }

        RayPoint point;
        point.ray_id = src.ray_id;
        point.step_index = src.step_index;
        point.source_index = src.source_index;
        point.angle_index = src.angle_index;
        point.frequency_hz = src.frequency_hz;
        point.launch_angle_deg = src.launch_angle_deg;
        point.ray_class = src.ray_class;
        point.event_type = src.event_type;
        point.range_km = src.range_km;
        point.depth_m = src.depth_m;
        point.tangent_r = src.tangent_r;
        point.tangent_z = src.tangent_z;
        point.ray_angle_deg = src.ray_angle_deg;
        point.vertical_direction = src.vertical_direction;
        point.top_bounces = src.top_bounces;
        point.bottom_bounces = src.bottom_bounces;
        point.turn_count = src.turn_count;
        point.is_water_turn = src.is_water_turn;
        point.amp = src.amp;
        point.q_r = src.q_r;
        point.q_z = src.q_z;
        rays[point.ray_id].push_back(point);
    }

    for (auto& item : rays)
    {
        std::sort(item.second.begin(), item.second.end(),
            [](const RayPoint& a, const RayPoint& b) {
                return a.step_index < b.step_index;
            });
    }
    return rays;
}

std::map<int, RaySummary> summarize_rays(const RayMap& rays)
{
    std::map<int, RaySummary> summaries;
    for (const auto& item : rays)
    {
        const auto& points = item.second;
        if (points.empty())
        {
            continue;
        }

        RaySummary summary;
        summary.ray_id = item.first;
        summary.ray_class = points.front().ray_class;
        summary.launch_angle_deg = points.front().launch_angle_deg;
        summary.min_depth_m = points.front().depth_m;
        summary.max_depth_m = points.front().depth_m;
        summary.point_count = static_cast<int>(points.size());

        for (const auto& point : points)
        {
            summary.max_range_km =
                std::max(summary.max_range_km, point.range_km);
            summary.min_depth_m =
                std::min(summary.min_depth_m, point.depth_m);
            summary.max_depth_m =
                std::max(summary.max_depth_m, point.depth_m);
            summary.top_bounces =
                std::max(summary.top_bounces, point.top_bounces);
            summary.bottom_bounces =
                std::max(summary.bottom_bounces, point.bottom_bounces);
            summary.total_turn_count =
                std::max(summary.total_turn_count, point.turn_count);
        }
        summaries[summary.ray_id] = summary;
    }
    return summaries;
}

bool crosses_target_depth(
    const RayPoint& a,
    const RayPoint& b,
    double target_depth_m,
    double& t)
{
    const double dz = b.depth_m - a.depth_m;
    if (std::abs(dz) < 1e-12)
    {
        return false;
    }

    const double da = a.depth_m - target_depth_m;
    const double db = b.depth_m - target_depth_m;
    if (!(da == 0.0 || db == 0.0 || da * db < 0.0))
    {
        return false;
    }

    t = (target_depth_m - a.depth_m) / dz;
    return t >= 0.0 && t <= 1.0;
}

template <typename Predicate>
std::vector<Crossing> collect_crossings(
    const RayMap& rays,
    double target_depth_m,
    double min_range_km,
    Predicate predicate)
{
    std::vector<Crossing> crossings;
    for (const auto& item : rays)
    {
        const auto& points = item.second;
        for (size_t i = 1; i < points.size(); ++i)
        {
            const RayPoint& a = points[i - 1];
            const RayPoint& b = points[i];
            if (!predicate(a, b))
            {
                continue;
            }

            double t = 0.0;
            if (!crosses_target_depth(a, b, target_depth_m, t))
            {
                continue;
            }

            Crossing crossing;
            crossing.ray_id = item.first;
            crossing.angle_index = a.angle_index;
            crossing.launch_angle_deg = a.launch_angle_deg;
            crossing.range_km = a.range_km + t * (b.range_km - a.range_km);
            crossing.amp = a.amp + t * (b.amp - a.amp);
            crossing.energy = crossing.amp * crossing.amp;
            const double qr = a.q_r + t * (b.q_r - a.q_r);
            const double qz = a.q_z + t * (b.q_z - a.q_z);
            crossing.q_abs = std::sqrt(qr * qr + qz * qz);
            crossing.vertical_direction =
                b.depth_m > a.depth_m ? 1 : -1;
            crossing.top_bounces = std::max(a.top_bounces, b.top_bounces);
            crossing.bottom_bounces =
                std::max(a.bottom_bounces, b.bottom_bounces);
            crossing.turn_count = std::max(a.turn_count, b.turn_count);

            if (crossing.range_km >= min_range_km)
            {
                crossings.push_back(crossing);
            }
        }
    }

    std::sort(crossings.begin(), crossings.end(),
        [](const Crossing& a, const Crossing& b) {
            return a.range_km < b.range_km;
    });
    return crossings;
}

RangeZone make_direct_zone_from_target_crossings(
    const std::vector<Crossing>& crossings,
    double max_range_km)
{
    RangeZone zone;
    std::set<int> ray_ids;

    for (const auto& crossing : crossings)
    {
        if (crossing.range_km <= 1e-5)
        {
            continue;
        }
        ray_ids.insert(crossing.ray_id);
        zone.right_range_km =
            std::max(zone.right_range_km, crossing.range_km);
    }

    if (zone.right_range_km <= 0.0)
    {
        return zone;
    }

    zone.detected = true;
    zone.left_range_km = 0.0;
    if (max_range_km > 0.0)
    {
        zone.right_range_km = std::min(zone.right_range_km, max_range_km);
    }
    zone.width_km = zone.right_range_km;
    zone.center_range_km = 0.5 * zone.right_range_km;
    zone.ray_count = static_cast<int>(ray_ids.size());
    return zone;
}

RangeZone make_direct_zone_from_pre_turn_reach(
    const RayMap& rays,
    double target_depth_m,
    double max_range_km,
    double direct_reach_quantile)
{
    RangeZone zone;
    std::set<int> ray_ids;
    std::vector<double> reachable_ranges;
    constexpr double depth_tolerance_m = 1e-6;

    for (const auto& item : rays)
    {
        double min_depth = 0.0;
        double max_depth = 0.0;
        double right_range = 0.0;
        bool started = false;

        for (const auto& point : item.second)
        {
            if (point.top_bounces != 0 || point.bottom_bounces != 0 ||
                point.turn_count != 0)
            {
                break;
            }

            if (!started)
            {
                min_depth = point.depth_m;
                max_depth = point.depth_m;
                started = true;
            }
            min_depth = std::min(min_depth, point.depth_m);
            max_depth = std::max(max_depth, point.depth_m);
            right_range = std::max(right_range, point.range_km);
        }

        if (!started || right_range <= 1e-5)
        {
            continue;
        }

        const bool target_reachable =
            target_depth_m >= min_depth - depth_tolerance_m &&
            target_depth_m <= max_depth + depth_tolerance_m;
        if (!target_reachable)
        {
            continue;
        }

        ray_ids.insert(item.first);
        reachable_ranges.push_back(right_range);
    }

    if (reachable_ranges.empty())
    {
        return zone;
    }

    std::sort(reachable_ranges.begin(), reachable_ranges.end());
    const double quantile = std::clamp(direct_reach_quantile, 0.0, 1.0);
    const size_t index = static_cast<size_t>(
        std::floor((reachable_ranges.size() - 1) * quantile));
    zone.right_range_km = reachable_ranges[index];

    zone.detected = true;
    zone.left_range_km = 0.0;
    if (max_range_km > 0.0)
    {
        zone.right_range_km = std::min(zone.right_range_km, max_range_km);
    }
    zone.width_km = zone.right_range_km;
    zone.center_range_km = 0.5 * zone.right_range_km;
    zone.ray_count = static_cast<int>(ray_ids.size());
    return zone;
}

std::vector<Crossing> collect_no_boundary_turn_points(
    const RayMap& rays,
    double min_range_km)
{
    std::vector<Crossing> turns;
    for (const auto& item : rays)
    {
        for (const auto& point : item.second)
        {
            const bool is_turn =
                point.is_water_turn != 0 ||
                point.event_type.find("TURN") != std::string::npos;
            if (!is_turn)
            {
                continue;
            }
            if (point.top_bounces != 0 || point.bottom_bounces != 0)
            {
                continue;
            }
            if (point.turn_count < 2 || point.range_km < min_range_km)
            {
                continue;
            }

            Crossing crossing;
            crossing.ray_id = item.first;
            crossing.angle_index = point.angle_index;
            crossing.launch_angle_deg = point.launch_angle_deg;
            crossing.range_km = point.range_km;
            crossing.amp = point.amp;
            crossing.energy = crossing.amp * crossing.amp;
            crossing.q_abs = std::sqrt(point.q_r * point.q_r +
                                       point.q_z * point.q_z);
            crossing.top_bounces = point.top_bounces;
            crossing.bottom_bounces = point.bottom_bounces;
            crossing.turn_count = point.turn_count;
            turns.push_back(crossing);
        }
    }

    std::sort(turns.begin(), turns.end(),
        [](const Crossing& a, const Crossing& b) {
            return a.range_km < b.range_km;
        });
    return turns;
}

std::vector<Crossing> merge_crossing_candidates(
    std::vector<Crossing> first,
    const std::vector<Crossing>& second)
{
    first.insert(first.end(), second.begin(), second.end());
    std::sort(first.begin(), first.end(),
        [](const Crossing& a, const Crossing& b) {
            if (a.range_km != b.range_km)
            {
                return a.range_km < b.range_km;
            }
            return a.ray_id < b.ray_id;
        });

    std::vector<Crossing> merged;
    for (const auto& crossing : first)
    {
        if (!merged.empty() &&
            merged.back().ray_id == crossing.ray_id &&
            std::abs(merged.back().range_km - crossing.range_km) < 1e-4)
        {
            if (crossing.q_abs < merged.back().q_abs)
            {
                merged.back() = crossing;
            }
            continue;
        }
        merged.push_back(crossing);
    }
    return merged;
}

int unique_ray_count(const std::vector<Crossing>& crossings)
{
    std::set<int> ids;
    for (const auto& crossing : crossings)
    {
        ids.insert(crossing.ray_id);
    }
    return static_cast<int>(ids.size());
}

RangeZone make_zone_from_group(
    const std::vector<Crossing>& group,
    double min_width_km,
    double max_range_km)
{
    RangeZone zone;
    if (group.empty())
    {
        return zone;
    }

    zone.detected = true;
    zone.ray_count = unique_ray_count(group);
    zone.left_range_km = group.front().range_km;
    zone.right_range_km = group.back().range_km;

    if (zone.right_range_km - zone.left_range_km < min_width_km)
    {
        const double center =
            0.5 * (zone.left_range_km + zone.right_range_km);
        zone.left_range_km = std::max(0.0, center - 0.5 * min_width_km);
        zone.right_range_km = center + 0.5 * min_width_km;
        if (max_range_km > 0.0)
        {
            zone.right_range_km = std::min(zone.right_range_km, max_range_km);
        }
    }

    zone.width_km = std::max(0.0, zone.right_range_km - zone.left_range_km);

    double weighted_sum = 0.0;
    double weight_sum = 0.0;
    for (const auto& crossing : group)
    {
        const double weight = 1.0 / std::max(crossing.q_abs, 1e-6);
        weighted_sum += crossing.range_km * weight;
        weight_sum += weight;
    }
    zone.center_range_km = weight_sum > 0.0
        ? weighted_sum / weight_sum
        : 0.5 * (zone.left_range_km + zone.right_range_km);
    return zone;
}

std::vector<RangeZone> cluster_crossings(
    const std::vector<Crossing>& crossings,
    double gap_km,
    int min_ray_count,
    double min_width_km,
    double max_range_km)
{
    std::vector<RangeZone> zones;
    if (crossings.empty())
    {
        return zones;
    }

    std::vector<Crossing> group;
    auto flush = [&]() {
        if (unique_ray_count(group) >= min_ray_count)
        {
            zones.push_back(make_zone_from_group(
                group,
                min_width_km,
                max_range_km));
        }
        group.clear();
    };

    group.push_back(crossings.front());
    for (size_t i = 1; i < crossings.size(); ++i)
    {
        if (crossings[i].range_km - group.back().range_km <= gap_km)
        {
            group.push_back(crossings[i]);
        }
        else
        {
            flush();
            group.push_back(crossings[i]);
        }
    }
    flush();
    return zones;
}

int longest_adjacent_angle_run(const std::vector<Crossing>& crossings)
{
    std::vector<int> angle_indices;
    angle_indices.reserve(crossings.size());
    for (const auto& crossing : crossings)
    {
        if (crossing.angle_index >= 0)
        {
            angle_indices.push_back(crossing.angle_index);
        }
    }
    std::sort(angle_indices.begin(), angle_indices.end());
    angle_indices.erase(
        std::unique(angle_indices.begin(), angle_indices.end()),
        angle_indices.end());
    if (angle_indices.empty()) return 0;

    int longest = 1;
    int current = 1;
    for (size_t i = 1; i < angle_indices.size(); ++i)
    {
        if (angle_indices[i] == angle_indices[i - 1] + 1)
        {
            ++current;
            longest = std::max(longest, current);
        }
        else
        {
            current = 1;
        }
    }
    return longest;
}

double adaptive_crossing_gap_km(
    const std::vector<Crossing>& sorted_crossings,
    double minimum_gap_km,
    double typical_gap_multiplier)
{
    std::vector<double> positive_gaps;
    positive_gaps.reserve(sorted_crossings.size());
    for (size_t i = 1; i < sorted_crossings.size(); ++i)
    {
        const double gap = sorted_crossings[i].range_km -
                           sorted_crossings[i - 1].range_km;
        if (gap > 1.0e-9 && std::isfinite(gap))
        {
            positive_gaps.push_back(gap);
        }
    }
    if (positive_gaps.empty())
    {
        return std::max(0.0, minimum_gap_km);
    }

    // 使用下中位数，避免只有少量样本时一个巨大的区间间隔反过来抬高
    // 聚类阈值，把物理上分离的两个区域错误连接起来。
    const size_t middle = (positive_gaps.size() - 1) / 2;
    std::nth_element(
        positive_gaps.begin(),
        positive_gaps.begin() + static_cast<std::ptrdiff_t>(middle),
        positive_gaps.end());
    const double median_gap = positive_gaps[middle];
    return std::max(
        std::max(0.0, minimum_gap_km),
        median_gap * std::max(1.0, typical_gap_multiplier));
}

/**
 * @brief 从目标深度交点的距离间隔中自动识别区域分界尺度。
 *
 * 交点按距离排序后，间隔通常同时包含三种数量级：高密度区域内部的正常
 * 间隔、个别声线换序或数值离群造成的中等缺口、不同高能量区域之间的大
 * 缺口。本函数在 log(gap) 上比较一至三个一维聚类模型，并只使用最大尺度
 * 与次大尺度之间的边界切分区域。这样不会因为声线数从91变为721而固定改变
 * 物理门限，也不会让一根换序声线制造的中等缺口轻易拆开整个区域。
 *
 * explicit_gap_km > 0 时保留历史显式门限能力；自动模式只使用无量纲的
 * minimum_scale_ratio 判断两个间隔尺度是否确实可分。
 */
double adaptive_density_gap_km(
    const std::vector<Crossing>& sorted_crossings,
    double explicit_gap_km,
    double minimum_scale_ratio)
{
    if (explicit_gap_km > 0.0 && std::isfinite(explicit_gap_km))
    {
        return explicit_gap_km;
    }

    std::vector<double> gaps;
    gaps.reserve(sorted_crossings.size());
    for (size_t i = 1; i < sorted_crossings.size(); ++i)
    {
        const double gap = sorted_crossings[i].range_km -
                           sorted_crossings[i - 1].range_km;
        if (gap > 1.0e-9 && std::isfinite(gap))
        {
            gaps.push_back(gap);
        }
    }
    if (gaps.empty())
    {
        return std::numeric_limits<double>::infinity();
    }
    if (gaps.size() == 1)
    {
        return std::nextafter(gaps.front(),
                              std::numeric_limits<double>::infinity());
    }

    std::vector<double> log_gaps;
    log_gaps.reserve(gaps.size());
    for (double gap : gaps) log_gaps.push_back(std::log(gap));
    std::sort(log_gaps.begin(), log_gaps.end());

    std::vector<double> unique_log_scales;
    unique_log_scales.reserve(log_gaps.size());
    unique_log_scales.push_back(log_gaps.front());
    for (size_t i = 1; i < log_gaps.size(); ++i)
    {
        if (std::abs(log_gaps[i] - log_gaps[i - 1]) > 1.0e-9)
        {
            unique_log_scales.push_back(log_gaps[i]);
        }
    }
    const int maximum_model_size = std::min(
        3, static_cast<int>(unique_log_scales.size()));

    double best_score = std::numeric_limits<double>::infinity();
    std::vector<double> best_centers(1, log_gaps[log_gaps.size() / 2]);
    const double sample_count = static_cast<double>(log_gaps.size());

    for (int cluster_count = 1;
         cluster_count <= maximum_model_size;
         ++cluster_count)
    {
        std::vector<double> centers(cluster_count, 0.0);
        for (int cluster = 0; cluster < cluster_count; ++cluster)
        {
            const size_t index = std::min(
                unique_log_scales.size() - 1,
                static_cast<size_t>((2 * cluster + 1) * unique_log_scales.size() /
                                    (2 * cluster_count)));
            centers[cluster] = unique_log_scales[index];
        }

        std::vector<int> assignment(log_gaps.size(), 0);
        bool valid_model = true;
        for (int iteration = 0; iteration < 32; ++iteration)
        {
            std::vector<double> sums(cluster_count, 0.0);
            std::vector<int> counts(cluster_count, 0);
            bool changed = false;
            for (size_t i = 0; i < log_gaps.size(); ++i)
            {
                int nearest = 0;
                double nearest_distance =
                    std::abs(log_gaps[i] - centers.front());
                for (int cluster = 1; cluster < cluster_count; ++cluster)
                {
                    const double distance =
                        std::abs(log_gaps[i] - centers[cluster]);
                    if (distance < nearest_distance)
                    {
                        nearest = cluster;
                        nearest_distance = distance;
                    }
                }
                changed = changed || assignment[i] != nearest;
                assignment[i] = nearest;
                sums[nearest] += log_gaps[i];
                ++counts[nearest];
            }
            for (int cluster = 0; cluster < cluster_count; ++cluster)
            {
                if (counts[cluster] == 0)
                {
                    valid_model = false;
                    break;
                }
                centers[cluster] = sums[cluster] / counts[cluster];
            }
            if (!valid_model || !changed) break;
        }
        if (!valid_model) continue;

        double squared_error = 0.0;
        for (size_t i = 0; i < log_gaps.size(); ++i)
        {
            const double error = log_gaps[i] - centers[assignment[i]];
            squared_error += error * error;
        }
        const double variance = std::max(squared_error / sample_count, 1.0e-12);
        const double parameter_count = 2.0 * cluster_count;
        const double bic = sample_count * std::log(variance) +
                           parameter_count * std::log(sample_count);
        if (bic < best_score)
        {
            best_score = bic;
            best_centers = centers;
        }
    }

    std::sort(best_centers.begin(), best_centers.end());
    const double maximum_gap = *std::max_element(gaps.begin(), gaps.end());
    // BIC 在重复间隔很多时可能把两个非常接近的大间隔各自拟合为一类。
    // 先按无量纲倍率合并无法分辨的相邻尺度，再寻找真正的大尺度分界。
    const double required_ratio = std::max(1.0, minimum_scale_ratio);
    while (best_centers.size() >= 2)
    {
        const size_t upper = best_centers.size() - 1;
        const size_t lower = upper - 1;
        if (std::exp(best_centers[upper] - best_centers[lower]) >=
            required_ratio)
        {
            break;
        }
        const double merged_center =
            0.5 * (best_centers[upper] + best_centers[lower]);
        best_centers.pop_back();
        best_centers.back() = merged_center;
    }
    if (best_centers.size() < 2)
    {
        return std::nextafter(maximum_gap,
                              std::numeric_limits<double>::infinity());
    }

    const double upper_center = best_centers.back();
    const double lower_center = best_centers[best_centers.size() - 2];
    const double scale_ratio = std::exp(upper_center - lower_center);
    if (scale_ratio < required_ratio)
    {
        return std::nextafter(maximum_gap,
                              std::numeric_limits<double>::infinity());
    }
    return std::exp(0.5 * (upper_center + lower_center));
}

std::vector<RangeZone> cluster_boundary_energy_crossings(
    const std::vector<Crossing>& sorted_crossings,
    const AnalyzerOptions& options,
    double max_range_km,
    double fixed_gap_km = -1.0)
{
    std::vector<RangeZone> zones;
    if (sorted_crossings.empty()) return zones;

    const double gap_km = fixed_gap_km >= 0.0
        ? fixed_gap_km
        : adaptive_density_gap_km(
              sorted_crossings,
              options.bottom_bounce_cluster_gap_km,
              options.bottom_bounce_density_separation_ratio);
    std::vector<Crossing> group;
    auto flush = [&]() {
        const int unique_rays = unique_ray_count(group);
        const int adjacent_rays = longest_adjacent_angle_run(group);
        const bool has_angle_support =
            options.min_bottom_bounce_adjacent_ray_count <= 1 ||
            adjacent_rays >= options.min_bottom_bounce_adjacent_ray_count;
        if (unique_rays >= options.min_bottom_bounce_ray_count &&
            has_angle_support)
        {
            zones.push_back(make_zone_from_group(
                group, options.min_bottom_bounce_width_km, max_range_km));
        }
        group.clear();
    };

    group.push_back(sorted_crossings.front());
    for (size_t i = 1; i < sorted_crossings.size(); ++i)
    {
        if (sorted_crossings[i].range_km - group.back().range_km <= gap_km)
        {
            group.push_back(sorted_crossings[i]);
        }
        else
        {
            flush();
            group.push_back(sorted_crossings[i]);
        }
    }
    flush();
    return zones;
}

RangeZone make_overall_zone_from_ranges(
    const std::vector<RangeZone>& zones,
    double max_range_km)
{
    RangeZone overall;
    if (zones.empty()) return overall;

    overall.detected = true;
    overall.left_range_km = zones.front().left_range_km;
    overall.right_range_km = zones.front().right_range_km;
    for (const auto& zone : zones)
    {
        overall.left_range_km = std::min(
            overall.left_range_km, zone.left_range_km);
        overall.right_range_km = std::max(
            overall.right_range_km, zone.right_range_km);
        overall.ray_count += zone.ray_count;
    }
    if (max_range_km > 0.0)
    {
        overall.right_range_km = std::min(
            overall.right_range_km, max_range_km);
    }
    overall.width_km = std::max(
        0.0, overall.right_range_km - overall.left_range_km);
    overall.center_range_km = 0.5 *
        (overall.left_range_km + overall.right_range_km);
    return overall;
}

RangeZone make_nearest_direct_branch(
    const std::vector<Crossing>& sorted_candidates,
    const AnalyzerOptions& options,
    double max_range_km)
{
    RangeZone direct;
    if (sorted_candidates.empty()) return direct;

    const double branch_gap_km = adaptive_crossing_gap_km(
        sorted_candidates,
        options.direct_cluster_gap_km,
        3.0);
    std::vector<Crossing> nearest_group;
    nearest_group.push_back(sorted_candidates.front());
    for (size_t i = 1; i < sorted_candidates.size(); ++i)
    {
        if (sorted_candidates[i].range_km -
                nearest_group.back().range_km > branch_gap_km)
        {
            break;
        }
        nearest_group.push_back(sorted_candidates[i]);
    }
    return make_direct_zone_from_target_crossings(
        nearest_group, max_range_km);
}

double zone_confidence_from_rays(int ray_count)
{
    if (ray_count <= 0) return 0.0;
    if (ray_count == 1) return 0.45;
    if (ray_count == 2) return 0.60;
    if (ray_count <= 5) return 0.75;
    return 0.90;
}

double convergence_gain_from_crossing_density(
    const RangeZone& range,
    const std::vector<Crossing>& all_candidates,
    double max_range_km)
{
    if (!range.detected || range.width_km <= 0.0 ||
        all_candidates.empty() || max_range_km <= 0.0)
    {
        return 0.0;
    }

    const double local_density =
        static_cast<double>(std::max(1, range.ray_count)) / range.width_km;
    const double baseline_density =
        static_cast<double>(unique_ray_count(all_candidates)) / max_range_km;
    if (local_density <= 0.0 || baseline_density <= 0.0)
    {
        return 0.0;
    }
    return 10.0 * std::log10(local_density / baseline_density);
}

double median_positive_q(std::vector<double> values)
{
    values.erase(
        std::remove_if(values.begin(), values.end(), [](double value) {
            return !std::isfinite(value) || value <= 0.0;
        }),
        values.end());
    if (values.empty()) return 0.0;

    const size_t middle = values.size() / 2U;
    std::nth_element(values.begin(), values.begin() + middle, values.end());
    const double upper = values[middle];
    if (values.size() % 2U != 0U) return upper;

    const double lower = *std::max_element(
        values.begin(), values.begin() + middle);
    return 0.5 * (lower + upper);
}

double convergence_q_focus_score(
    const RangeZone& range,
    const std::vector<Crossing>& all_candidates,
    double reference_q)
{
    if (!range.detected || !(reference_q > 0.0)) return 0.0;

    std::vector<double> local_q;
    local_q.reserve(static_cast<size_t>(std::max(1, range.ray_count)));
    for (const auto& crossing : all_candidates)
    {
        if (crossing.range_km >= range.left_range_km &&
            crossing.range_km <= range.right_range_km &&
            std::isfinite(crossing.q_abs) && crossing.q_abs > 0.0)
        {
            local_q.push_back(crossing.q_abs);
        }
    }
    const double local_median_q = median_positive_q(std::move(local_q));
    if (!(local_median_q > 0.0)) return 0.0;

    // q具有量纲，不能设置全球固定阈值。这里只比较同一次计算内部的相对尺度：
    // 区域中位q越小于完整候选中位q，焦散证据越强；反之只是不加分，不删区。
    return std::clamp(
        1.0 - local_median_q / reference_q,
        0.0,
        1.0);
}

std::vector<ConvergenceZone> make_convergence_zones(
    const std::vector<Crossing>& crossings,
    const AnalyzerOptions& options,
    double max_range_km)
{
    // 会聚区宽度必须来自同一传播分支在目标深度上的真实左右边界交点。
    // 先按自主反转周期和穿越方向隔离分支，避免同一声线的上行、下行交点
    // 在仅按距离排序时被拆成重叠区域。分支内仍按目标深度交点的连续距离
    // 聚类，但不再施加固定公里数或中心距离百分比形式的最小宽度。
    std::map<std::pair<int, int>, std::vector<Crossing>> branch_crossings;
    for (const auto& crossing : crossings)
    {
        branch_crossings[{crossing.turn_count,
                          crossing.vertical_direction}].push_back(crossing);
    }

    // 所有分支共享同一个由完整候选集识别出的密度尺度。若分别估计，每个
    // turn_count 分支只看到自身局部间距，单根换序声线反而可能被当成新区。
    const double density_gap_km = adaptive_density_gap_km(
        crossings,
        options.convergence_cluster_gap_km,
        options.convergence_density_separation_ratio);

    std::vector<double> all_positive_q;
    all_positive_q.reserve(crossings.size());
    for (const auto& crossing : crossings)
    {
        if (std::isfinite(crossing.q_abs) && crossing.q_abs > 0.0)
        {
            all_positive_q.push_back(crossing.q_abs);
        }
    }
    const double reference_q = median_positive_q(std::move(all_positive_q));

    std::vector<RangeZone> ranges;
    for (auto& branch : branch_crossings)
    {
        auto& points = branch.second;
        std::sort(points.begin(), points.end(),
            [](const Crossing& a, const Crossing& b) {
                if (a.range_km != b.range_km) return a.range_km < b.range_km;
                return a.ray_id < b.ray_id;
            });
        auto branch_ranges = cluster_crossings(
            points,
            density_gap_km,
            options.min_convergence_ray_count,
            0.0,
            max_range_km);
        ranges.insert(ranges.end(), branch_ranges.begin(), branch_ranges.end());
    }
    std::sort(ranges.begin(), ranges.end(),
        [](const RangeZone& a, const RangeZone& b) {
            return a.left_range_km < b.left_range_km;
        });

    // 不同上/下行分支可能共同覆盖同一个物理会聚区。这里只合并真实边界已经
    // 相交的区间，不增加任何经验间隔；分离区间之间即使距离很近也保持独立。
    std::vector<RangeZone> merged_ranges;
    for (const auto& range : ranges)
    {
        if (merged_ranges.empty() ||
            range.left_range_km > merged_ranges.back().right_range_km)
        {
            merged_ranges.push_back(range);
            continue;
        }

        auto& merged = merged_ranges.back();
        merged.right_range_km = std::max(
            merged.right_range_km, range.right_range_km);
        merged.width_km = merged.right_range_km - merged.left_range_km;
        merged.center_range_km =
            0.5 * (merged.left_range_km + merged.right_range_km);
        merged.ray_count = std::max(merged.ray_count, range.ray_count);
    }
    ranges.swap(merged_ranges);

    std::vector<ConvergenceZone> zones;
    for (auto range : ranges)
    {
        ConvergenceZone zone;
        zone.range = range;
        zone.geometric_gain_db = convergence_gain_from_crossing_density(
            range,
            crossings,
            max_range_km);
        zone.q_focus_score = convergence_q_focus_score(
            range,
            crossings,
            reference_q);
        zone.confidence = std::min(
            1.0,
            zone_confidence_from_rays(range.ray_count) +
                std::max(0.0, zone.geometric_gain_db) * 0.01 +
                0.15 * zone.q_focus_score);
        zones.push_back(zone);
    }
    return zones;
}

std::vector<RangeZone> make_shadow_zones(
    const std::vector<Crossing>& all_crossings,
    double max_range_km,
    const AnalyzerOptions& options)
{
    std::vector<RangeZone> shadows;
    if (max_range_km <= 0.0)
    {
        return shadows;
    }

    const auto coverage = cluster_crossings(
        all_crossings,
        options.shadow_gap_km,
        1,
        0.0,
        max_range_km);

    double cursor = 0.0;
    for (const auto& zone : coverage)
    {
        if (zone.left_range_km - cursor >= options.shadow_gap_km)
        {
            RangeZone shadow;
            shadow.detected = true;
            shadow.left_range_km = cursor;
            shadow.right_range_km = zone.left_range_km;
            shadow.width_km = shadow.right_range_km - shadow.left_range_km;
            shadow.center_range_km =
                0.5 * (shadow.left_range_km + shadow.right_range_km);
            shadows.push_back(shadow);
        }
        cursor = std::max(cursor, zone.right_range_km);
    }

    if (max_range_km - cursor >= options.shadow_gap_km)
    {
        RangeZone shadow;
        shadow.detected = true;
        shadow.left_range_km = cursor;
        shadow.right_range_km = max_range_km;
        shadow.width_km = shadow.right_range_km - shadow.left_range_km;
        shadow.center_range_km =
            0.5 * (shadow.left_range_km + shadow.right_range_km);
        shadows.push_back(shadow);
    }
    return shadows;
}

std::vector<RangeZone> make_energy_shadow_zones(
    const std::vector<Crossing>& all_crossings,
    double max_range_km,
    const AnalyzerOptions& options)
{
    if (all_crossings.empty())
    {
        return make_shadow_zones(all_crossings, max_range_km, options);
    }
    if (max_range_km <= 0.0)
    {
        return {};
    }

    double bin_width_km = std::max(0.05, options.energy_bin_width_km);
    int bin_count = static_cast<int>(std::ceil(max_range_km / bin_width_km));
    if (bin_count <= 0)
    {
        return {};
    }
    if (bin_count > 200000)
    {
        bin_count = 200000;
        bin_width_km = max_range_km / static_cast<double>(bin_count);
    }

    std::vector<double> energy(static_cast<size_t>(bin_count), 0.0);
    for (const auto& crossing : all_crossings)
    {
        if (crossing.range_km < 0.0 || crossing.range_km > max_range_km)
        {
            continue;
        }
        int index = static_cast<int>(crossing.range_km / bin_width_km);
        index = std::clamp(index, 0, bin_count - 1);
        energy[static_cast<size_t>(index)] +=
            std::max(0.0, crossing.energy);
    }

    const double peak_energy =
        *std::max_element(energy.begin(), energy.end());
    if (peak_energy <= 0.0 || !std::isfinite(peak_energy))
    {
        return make_shadow_zones(all_crossings, max_range_km, options);
    }

    const double threshold =
        peak_energy * std::clamp(options.shadow_energy_fraction, 0.0, 1.0);

    std::vector<RangeZone> shadows;
    int start_bin = -1;
    auto flush = [&](int end_bin_exclusive) {
        if (start_bin < 0)
        {
            return;
        }
        RangeZone shadow;
        shadow.detected = true;
        shadow.left_range_km = start_bin * bin_width_km;
        shadow.right_range_km =
            std::min(max_range_km, end_bin_exclusive * bin_width_km);
        shadow.width_km = shadow.right_range_km - shadow.left_range_km;
        shadow.center_range_km =
            0.5 * (shadow.left_range_km + shadow.right_range_km);
        if (shadow.width_km >= options.shadow_gap_km)
        {
            shadows.push_back(shadow);
        }
        start_bin = -1;
    };

    for (int i = 0; i < bin_count; ++i)
    {
        const bool low_energy =
            energy[static_cast<size_t>(i)] <= threshold;
        if (low_energy && start_bin < 0)
        {
            start_bin = i;
        }
        else if (!low_energy)
        {
            flush(i);
        }
    }
    flush(bin_count);
    return shadows;
}

WaveguideInfo make_waveguide(
    const std::string& type,
    const std::vector<RaySummary>& rays,
    bool confirmed,
    const std::string& evidence,
    int min_ray_count)
{
    WaveguideInfo info;
    info.type = type;
    info.confirmed = confirmed;
    info.evidence = evidence;
    if (static_cast<int>(rays.size()) < min_ray_count)
    {
        return info;
    }

    info.present = true;
    info.ray_count = static_cast<int>(rays.size());
    info.min_depth_m = rays.front().min_depth_m;
    info.max_depth_m = rays.front().max_depth_m;
    for (const auto& ray : rays)
    {
        info.max_range_km = std::max(info.max_range_km, ray.max_range_km);
        info.min_depth_m = std::min(info.min_depth_m, ray.min_depth_m);
        info.max_depth_m = std::max(info.max_depth_m, ray.max_depth_m);
    }
    info.confidence = std::min(
        0.95,
        zone_confidence_from_rays(info.ray_count) +
            (confirmed ? 0.10 : 0.0));
    return info;
}

std::vector<WaveguideInfo> detect_waveguides(
    const std::map<int, RaySummary>& summaries,
    const AnalyzerOptions& options)
{
    const bool has_surface_limit =
        std::isfinite(options.surface_duct_max_depth_m);
    const bool has_deep_limits =
        std::isfinite(options.deep_channel_min_depth_m) &&
        std::isfinite(options.deep_channel_max_depth_m);

    std::vector<RaySummary> surface_reflected;
    std::vector<RaySummary> surface_refracted;
    std::vector<RaySummary> deep_channel;

    for (const auto& item : summaries)
    {
        const RaySummary& ray = item.second;
        if (ray.max_range_km < options.min_waveguide_range_km)
        {
            continue;
        }

        const bool inside_surface =
            !has_surface_limit ||
            ray.max_depth_m <= options.surface_duct_max_depth_m;
        if (ray.top_bounces > 0 && ray.bottom_bounces == 0 && inside_surface)
        {
            surface_reflected.push_back(ray);
        }

        if (ray.top_bounces == 0 && ray.bottom_bounces == 0 &&
            ray.total_turn_count > 0 && inside_surface)
        {
            surface_refracted.push_back(ray);
        }

        const bool inside_deep =
            !has_deep_limits ||
            (ray.min_depth_m >= options.deep_channel_min_depth_m &&
             ray.max_depth_m <= options.deep_channel_max_depth_m);
        if (ray.top_bounces == 0 && ray.bottom_bounces == 0 &&
            ray.total_turn_count >= 2 && inside_deep)
        {
            deep_channel.push_back(ray);
        }
    }

    std::vector<WaveguideInfo> waveguides;
    waveguides.push_back(make_waveguide(
        "surface_reflected",
        surface_reflected,
        has_surface_limit,
        has_surface_limit
            ? "surface-only reflected rays constrained by supplied surface duct depth"
            : "surface-only reflected rays detected; no surface duct depth was supplied",
        options.min_waveguide_ray_count));
    waveguides.push_back(make_waveguide(
        "surface_refracted",
        surface_refracted,
        has_surface_limit,
        has_surface_limit
            ? "no-boundary turning rays constrained by supplied surface duct depth"
            : "no-boundary turning rays detected; no surface duct depth was supplied",
        options.min_waveguide_ray_count));
    waveguides.push_back(make_waveguide(
        "deep_sound_channel",
        deep_channel,
        has_deep_limits,
        has_deep_limits
            ? "no-boundary multi-turn rays constrained by supplied deep-channel depth bounds"
            : "no-boundary multi-turn rays detected; no deep-channel depth bounds were supplied",
        options.min_waveguide_ray_count));
    return waveguides;
}

std::vector<WaveguideInfo> apply_target_depth_to_waveguides(
    const std::vector<WaveguideInfo>& waveguides,
    double target_depth_m,
    const AnalyzerOptions& options)
{
    std::vector<WaveguideInfo> adjusted = waveguides;
    for (auto& info : adjusted)
    {
        bool covered = false;
        if (info.present)
        {
            if (info.type == "surface_reflected" ||
                info.type == "surface_refracted")
            {
                if (std::isfinite(options.surface_duct_max_depth_m))
                {
                    covered = target_depth_m <= options.surface_duct_max_depth_m;
                }
                else
                {
                    covered = target_depth_m >= info.min_depth_m &&
                              target_depth_m <= info.max_depth_m;
                }
            }
            else if (info.type == "deep_sound_channel")
            {
                if (std::isfinite(options.deep_channel_min_depth_m) &&
                    std::isfinite(options.deep_channel_max_depth_m))
                {
                    covered =
                        target_depth_m >= options.deep_channel_min_depth_m &&
                        target_depth_m <= options.deep_channel_max_depth_m;
                }
                else
                {
                    covered = target_depth_m >= info.min_depth_m &&
                              target_depth_m <= info.max_depth_m;
                }
            }
            else
            {
                covered = target_depth_m >= info.min_depth_m &&
                          target_depth_m <= info.max_depth_m;
            }
        }
        info.target_depth_covered = covered;
        info.relevant_to_target = info.present && covered;
    }
    return adjusted;
}

void append_range_table(
    std::vector<PhenomenonRange>& table,
    const std::string& phenomenon,
    const std::string& phenomenon_zh,
    const RangeZone& range,
    double confidence,
    const std::string& source,
    double geometric_gain_db = std::numeric_limits<double>::quiet_NaN())
{
    if (!range.detected)
    {
        return;
    }

    PhenomenonRange row;
    row.phenomenon = phenomenon;
    row.phenomenon_zh = phenomenon_zh;
    row.range = range;
    row.confidence_hint = confidence;
    row.source = source;
    row.geometric_gain_db = geometric_gain_db;
    table.push_back(row);
}

void build_range_table(AcousticFeatureReport& report)
{
    append_range_table(
        report.range_phenomenon_table,
        "direct_sound_zone",
        "direct sound zone",
        report.direct_zone,
        0.80,
        "direct_zone");

    for (size_t i = 0; i < report.convergence_zones.size(); ++i)
    {
        append_range_table(
            report.range_phenomenon_table,
            "convergence_zone",
            "convergence zone",
            report.convergence_zones[i].range,
            report.convergence_zones[i].confidence,
            "convergence_zones[" + std::to_string(i) + "]",
            report.convergence_zones[i].geometric_gain_db);
    }

    for (size_t i = 0; i < report.bottom_bounce_zones.size(); ++i)
    {
        append_range_table(
            report.range_phenomenon_table,
            "boundary_energy_zone",
            "boundary-reflected high-energy zone",
            report.bottom_bounce_zones[i],
            zone_confidence_from_rays(report.bottom_bounce_zones[i].ray_count),
            "bottom_bounce_zones[" + std::to_string(i) + "]");
    }

    for (size_t i = 0; i < report.shadow_zones.size(); ++i)
    {
        append_range_table(
            report.range_phenomenon_table,
            "geometric_shadow_zone",
            "geometric shadow zone",
            report.shadow_zones[i],
            0.65,
            "shadow_zones[" + std::to_string(i) + "]");
    }

    std::sort(
        report.range_phenomenon_table.begin(),
        report.range_phenomenon_table.end(),
        [](const PhenomenonRange& a, const PhenomenonRange& b) {
            if (a.range.left_range_km != b.range.left_range_km)
            {
                return a.range.left_range_km < b.range.left_range_km;
            }
            return a.phenomenon < b.phenomenon;
        });
}

void append_zone_json(std::ostringstream& out, const RangeZone& zone)
{
    out << "{\"detected\":" << (zone.detected ? "true" : "false")
        << ",\"center_range_km\":" << zone.center_range_km
        << ",\"left_range_km\":" << zone.left_range_km
        << ",\"right_range_km\":" << zone.right_range_km
        << ",\"width_km\":" << zone.width_km
        << ",\"ray_count\":" << zone.ray_count << '}';
}

double resolve_max_range_km(
    const std::map<int, RaySummary>& summaries,
    const AnalyzerOptions& options)
{
    double max_range_km = options.maximum_range_km;
    if (max_range_km > 0.0)
    {
        return max_range_km;
    }

    for (const auto& item : summaries)
    {
        max_range_km = std::max(max_range_km, item.second.max_range_km);
    }
    return max_range_km;
}

AcousticFeatureReport analyze_acoustic_feature_dataset(
    const RayMap& rays,
    const std::vector<WaveguideInfo>& waveguides,
    const std::string& acoustic_feature_csv,
    double target_depth_m,
    double max_range_km,
    const AnalyzerOptions& options)
{
    const auto direct_crossings = collect_crossings(
        rays,
        target_depth_m,
        1e-5,
        [](const RayPoint& a, const RayPoint& b) {
            return a.top_bounces == 0 && b.top_bounces == 0 &&
                   a.bottom_bounces == 0 && b.bottom_bounces == 0 &&
                   a.turn_count == 0 && b.turn_count == 0;
        });

    RangeZone direct_zone =
        make_direct_zone_from_target_crossings(direct_crossings, max_range_km);
    if (!direct_zone.detected)
    {
        direct_zone = make_direct_zone_from_pre_turn_reach(
            rays,
            target_depth_m,
            max_range_km,
            options.direct_reach_quantile);
    }

    const double convergence_min_range = std::max(
        options.min_convergence_range_km,
        direct_zone.detected
            ? direct_zone.right_range_km +
                  options.convergence_after_direct_margin_km
            : options.min_convergence_range_km);

    const auto convergence_crossings_at_target_depth = collect_crossings(
        rays,
        target_depth_m,
        convergence_min_range,
        [](const RayPoint& a, const RayPoint& b) {
            return a.top_bounces == 0 && b.top_bounces == 0 &&
                   a.bottom_bounces == 0 && b.bottom_bounces == 0 &&
                   (a.turn_count > 0 || b.turn_count > 0);
        });
    const auto convergence_turn_points =
        collect_no_boundary_turn_points(rays, convergence_min_range);
    const auto convergence_candidates = merge_crossing_candidates(
        convergence_crossings_at_target_depth,
        convergence_turn_points);

    const auto bottom_bounce_crossings = collect_crossings(
        rays,
        target_depth_m,
        options.min_bottom_bounce_range_km,
        [](const RayPoint& a, const RayPoint& b) {
            return a.top_bounces + a.bottom_bounces > 0 &&
                   b.top_bounces + b.bottom_bounces > 0;
        });

    const auto all_crossings = collect_crossings(
        rays,
        target_depth_m,
        0.0,
        [](const RayPoint&, const RayPoint&) { return true; });

    AcousticFeatureReport report;
    report.input_csv = acoustic_feature_csv;
    report.target_depth_m = target_depth_m;
    report.analyzed_max_range_km = max_range_km;
    report.direct_zone = direct_zone;
    report.convergence_zones = make_convergence_zones(
        convergence_candidates,
        options,
        max_range_km);
    report.bottom_bounce_zones = cluster_boundary_energy_crossings(
        bottom_bounce_crossings,
        options,
        max_range_km);
    report.shadow_zones = make_energy_shadow_zones(
        all_crossings,
        max_range_km,
        options);
    report.waveguides = apply_target_depth_to_waveguides(
        waveguides,
        target_depth_m,
        options);

    if (!direct_zone.detected)
    {
        report.diagnostics.push_back(
            "No nonzero target-depth crossing from no-boundary rays was found; direct zone is unavailable.");
    }
    if (report.convergence_zones.empty() && !convergence_candidates.empty())
    {
        report.diagnostics.push_back(
            "No-boundary convergence candidates exist, but no cluster passed the current settings.");
    }
    if (report.convergence_zones.empty() && convergence_candidates.empty())
    {
        report.diagnostics.push_back(
            "No refractive convergence target-depth crossing or no-boundary repeated turn point was detected after the direct-zone margin.");
    }
    if (all_crossings.empty())
    {
        report.diagnostics.push_back(
            "No ray crossing at target depth was found; shadow result is dominated by missing coverage.");
    }

    build_range_table(report);
    return report;
}

FastHighValueRangeReport analyze_fast_high_value_dataset(
    const RayMap& rays,
    const std::string& input_label,
    double target_depth_m,
    double max_range_km,
    const AnalyzerOptions& options)
{
    const auto direct_crossings = collect_crossings(
        rays,
        target_depth_m,
        1e-5,
        [](const RayPoint& a, const RayPoint& b) {
            return a.top_bounces == 0 && b.top_bounces == 0 &&
                   a.bottom_bounces == 0 && b.bottom_bounces == 0 &&
                   a.turn_count <= 1 && b.turn_count <= 1;
        });

    RangeZone direct_zone =
        make_direct_zone_from_target_crossings(direct_crossings, max_range_km);
    if (!direct_zone.detected)
    {
        direct_zone = make_direct_zone_from_pre_turn_reach(
            rays,
            target_depth_m,
            max_range_km,
            options.direct_reach_quantile);
    }

    const double convergence_min_range = std::max(
        options.min_convergence_range_km,
        direct_zone.detected
            ? direct_zone.right_range_km +
                  options.convergence_after_direct_margin_km
            : options.min_convergence_range_km);
    const auto convergence_crossings = collect_crossings(
        rays,
        target_depth_m,
        convergence_min_range,
        [](const RayPoint& a, const RayPoint& b) {
            return a.top_bounces == 0 && b.top_bounces == 0 &&
                   a.bottom_bounces == 0 && b.bottom_bounces == 0 &&
                   (a.turn_count > 0 || b.turn_count > 0);
        });
    // 快速会聚区必须真实穿过目标深度。任意深度上的水中反转点不能作为
    // 会聚区候选，否则目标深度变化时会得到几乎相同的伪区域。
    const auto& convergence_candidates = convergence_crossings;

    const auto bottom_bounce_crossings = collect_crossings(
        rays,
        target_depth_m,
        options.min_bottom_bounce_range_km,
        [](const RayPoint& a, const RayPoint& b) {
            return a.top_bounces + a.bottom_bounces > 0 &&
                   b.top_bounces + b.bottom_bounces > 0;
        });

    FastHighValueRangeReport report;
    report.input_label = input_label;
    report.target_depth_m = target_depth_m;
    report.analyzed_max_range_km = max_range_km;
    report.direct_zone = direct_zone;
    report.convergence_zones = make_convergence_zones(
        convergence_candidates,
        options,
        max_range_km);

    std::vector<double> thresholds = options.bottom_bounce_amp_thresholds;
    thresholds.erase(
        std::remove_if(
            thresholds.begin(), thresholds.end(),
            [](double value) { return !std::isfinite(value) || value < 0.0; }),
        thresholds.end());

    // 聚类尺度必须由完整的边界多途候选集确定，并在不同有效能量阈值之间
    // 保持不变。否则降低阈值新增交点后，中位间隔会反过来改变聚类尺度，
    // 造成高阈值下已经存在的反弹区在低阈值下消失，违反集合单调性。
    const double bottom_bounce_gap_km = adaptive_density_gap_km(
        bottom_bounce_crossings,
        options.bottom_bounce_cluster_gap_km,
        options.bottom_bounce_density_separation_ratio);
    std::sort(thresholds.begin(), thresholds.end(), std::greater<double>());
    thresholds.erase(
        std::unique(
            thresholds.begin(), thresholds.end(),
            [](double a, double b) { return std::abs(a - b) < 1e-12; }),
        thresholds.end());

    for (double threshold : thresholds)
    {
        std::vector<Crossing> selected;
        std::copy_if(
            bottom_bounce_crossings.begin(),
            bottom_bounce_crossings.end(),
            std::back_inserter(selected),
            [threshold](const Crossing& crossing) {
                return std::isfinite(crossing.amp) &&
                       crossing.amp >= threshold;
            });

        AmpThresholdBounceRange range;
        range.amp_threshold = threshold;
        range.zones = cluster_boundary_energy_crossings(
            selected, options, max_range_km, bottom_bounce_gap_km);
        range.overall_range = make_overall_zone_from_ranges(
            range.zones, max_range_km);
        report.bottom_bounce_ranges.push_back(std::move(range));
    }

    if (!report.direct_zone.detected)
    {
        report.diagnostics.push_back(
            "No direct-sound range was detected at the target depth.");
    }
    if (report.convergence_zones.empty())
    {
        report.diagnostics.push_back(
            "No convergence-zone range was detected at the target depth.");
    }
    if (bottom_bounce_crossings.empty())
    {
        report.diagnostics.push_back(
            "No boundary-reflected crossing was detected at the target depth.");
    }
    return report;
}

void sort_and_deduplicate_crossings(std::vector<Crossing>& crossings)
{
    std::sort(crossings.begin(), crossings.end(),
        [](const Crossing& a, const Crossing& b) {
            if (a.ray_id != b.ray_id) return a.ray_id < b.ray_id;
            return a.range_km < b.range_km;
        });

    std::vector<Crossing> deduplicated;
    deduplicated.reserve(crossings.size());
    for (const auto& crossing : crossings)
    {
        if (!deduplicated.empty() &&
            deduplicated.back().ray_id == crossing.ray_id &&
            std::abs(deduplicated.back().range_km - crossing.range_km) < 1.0e-6)
        {
            if (crossing.q_abs < deduplicated.back().q_abs)
            {
                deduplicated.back() = crossing;
            }
            continue;
        }
        deduplicated.push_back(crossing);
    }

    std::sort(deduplicated.begin(), deduplicated.end(),
        [](const Crossing& a, const Crossing& b) {
            if (a.range_km != b.range_km) return a.range_km < b.range_km;
            return a.ray_id < b.ray_id;
        });
    crossings.swap(deduplicated);
}

FastHighValueRangeReport analyze_fast_crossing_dataset(
    const std::vector<FastTargetDepthCrossing>& input_crossings,
    const std::string& input_label,
    double target_depth_m,
    double max_range_km,
    const AnalyzerOptions& options)
{
    std::vector<Crossing> all_crossings;
    all_crossings.reserve(input_crossings.size());
    for (const auto& input : input_crossings)
    {
        if (input.ray_id < 0 || !std::isfinite(input.range_km) ||
            input.range_km < 0.0)
        {
            continue;
        }
        Crossing crossing;
        crossing.ray_id = input.ray_id;
        crossing.angle_index = input.angle_index;
        crossing.launch_angle_deg = input.launch_angle_deg;
        crossing.range_km = input.range_km;
        crossing.amp = input.amp;
        crossing.energy = input.amp * input.amp;
        crossing.q_abs = input.q_abs;
        crossing.normalized_effective_amp =
            input.normalized_effective_amp;
        crossing.vertical_direction = input.vertical_direction;
        crossing.top_bounces = input.top_bounces;
        crossing.bottom_bounces = input.bottom_bounces;
        crossing.turn_count = input.turn_count;
        all_crossings.push_back(crossing);
    }
    sort_and_deduplicate_crossings(all_crossings);

    // 每根声线只保留最早的无边界、至多一次水中反转交点作为近程分支候选。
    // 再按交点间隔取距离最近的连续簇作为直达区；一次深折射后在远处返回
    // 目标深度的交点会落到明显间隔之后，不会被直达区错误吞并。
    std::unordered_map<int, Crossing> earliest_direct_by_ray;
    for (const auto& crossing : all_crossings)
    {
        if (crossing.range_km <= 1.0e-5 || crossing.top_bounces != 0 ||
            crossing.bottom_bounces != 0 || crossing.turn_count > 1)
        {
            continue;
        }
        const auto found = earliest_direct_by_ray.find(crossing.ray_id);
        if (found == earliest_direct_by_ray.end() ||
            crossing.range_km < found->second.range_km)
        {
            earliest_direct_by_ray[crossing.ray_id] = crossing;
        }
    }

    std::vector<Crossing> direct_crossings;
    direct_crossings.reserve(earliest_direct_by_ray.size());
    for (const auto& item : earliest_direct_by_ray)
    {
        direct_crossings.push_back(item.second);
    }
    sort_and_deduplicate_crossings(direct_crossings);
    const RangeZone direct_zone = make_nearest_direct_branch(
        direct_crossings, options, max_range_km);

    const double convergence_min_range = std::max(
        options.min_convergence_range_km,
        direct_zone.detected
            ? direct_zone.right_range_km +
                  std::max(0.0, options.convergence_after_direct_margin_km)
            : options.min_convergence_range_km);

    std::vector<Crossing> convergence_crossings;
    std::vector<Crossing> bottom_bounce_crossings;
    for (const auto& crossing : all_crossings)
    {
        // 会聚候选只要求是直达分支之后的无边界目标深度交点。第一会聚区
        // 可能只经历一次深折射反转，不能用固定的 turn_count>=2 排除它。
        if (crossing.top_bounces == 0 && crossing.bottom_bounces == 0 &&
            crossing.turn_count > 0 &&
            crossing.range_km >= convergence_min_range)
        {
            convergence_crossings.push_back(crossing);
        }
        if (crossing.top_bounces + crossing.bottom_bounces > 0 &&
            crossing.range_km >= options.min_bottom_bounce_range_km)
        {
            bottom_bounce_crossings.push_back(crossing);
        }
    }
    // all_crossings 已按距离排序并去重，按顺序筛出的两个子集无需再次排序。

    FastHighValueRangeReport report;
    report.input_label = input_label;
    report.target_depth_m = target_depth_m;
    report.analyzed_max_range_km = max_range_km;
    report.direct_zone = direct_zone;
    report.convergence_zones = make_convergence_zones(
        convergence_crossings, options, max_range_km);

    std::vector<double> thresholds = options.bottom_bounce_amp_thresholds;
    thresholds.erase(
        std::remove_if(thresholds.begin(), thresholds.end(),
            [](double value) {
                return !std::isfinite(value) || value < 0.0;
            }),
        thresholds.end());
    std::sort(thresholds.begin(), thresholds.end(), std::greater<double>());
    thresholds.erase(
        std::unique(thresholds.begin(), thresholds.end(),
            [](double a, double b) { return std::abs(a - b) < 1.0e-12; }),
        thresholds.end());

    const double bottom_bounce_gap_km = adaptive_density_gap_km(
        bottom_bounce_crossings,
        options.bottom_bounce_cluster_gap_km,
        options.bottom_bounce_density_separation_ratio);

    for (double threshold : thresholds)
    {
        std::vector<Crossing> selected;
        std::copy_if(
            bottom_bounce_crossings.begin(),
            bottom_bounce_crossings.end(),
            std::back_inserter(selected),
            [threshold](const Crossing& crossing) {
                const double score =
                    std::isfinite(crossing.normalized_effective_amp)
                        ? crossing.normalized_effective_amp
                        : crossing.amp;
                return std::isfinite(score) && score >= threshold;
            });

        AmpThresholdBounceRange range;
        range.amp_threshold = threshold;
        range.zones = cluster_boundary_energy_crossings(
            selected, options, max_range_km, bottom_bounce_gap_km);
        range.overall_range = make_overall_zone_from_ranges(
            range.zones, max_range_km);
        report.bottom_bounce_ranges.push_back(std::move(range));
    }

    if (!report.direct_zone.detected)
    {
        report.diagnostics.push_back(
            "No direct target-depth crossing with at most one water turn was detected.");
    }
    if (report.convergence_zones.empty())
    {
        report.diagnostics.push_back(
            "No post-direct refractive crossing cluster was detected at the target depth.");
    }
    if (bottom_bounce_crossings.empty())
    {
        report.diagnostics.push_back(
            "No boundary-reflected crossing was detected at the target depth.");
    }
    return report;
}

} // namespace

AcousticFeatureReport analyze_acoustic_feature_points(
    const std::vector<AcousticFeatureRayPoint>& points,
    double target_depth_m,
    const AnalyzerOptions& options,
    const std::string& input_label)
{
    const RayMap rays = make_ray_map_from_points(points);
    if (rays.empty())
    {
        throw std::runtime_error("No valid rays found in memory points.");
    }

    const auto summaries = summarize_rays(rays);
    const double max_range_km = resolve_max_range_km(summaries, options);
    const auto waveguides = options.enable_waveguide_analysis
        ? detect_waveguides(summaries, options)
        : std::vector<WaveguideInfo>{};
    return analyze_acoustic_feature_dataset(
        rays,
        waveguides,
        input_label,
        target_depth_m,
        max_range_km,
        options);
}

AcousticFeatureBatchReport analyze_acoustic_feature_points_multi(
    const std::vector<AcousticFeatureRayPoint>& points,
    const std::vector<double>& target_depths_m,
    const AnalyzerOptions& options,
    const std::string& input_label)
{
    if (target_depths_m.empty())
    {
        throw std::runtime_error("No target depths were supplied.");
    }

    const RayMap rays = make_ray_map_from_points(points);
    if (rays.empty())
    {
        throw std::runtime_error("No valid rays found in memory points.");
    }

    const auto summaries = summarize_rays(rays);
    const double max_range_km = resolve_max_range_km(summaries, options);
    const auto waveguides = options.enable_waveguide_analysis
        ? detect_waveguides(summaries, options)
        : std::vector<WaveguideInfo>{};

    AcousticFeatureBatchReport batch;
    batch.input_csv = input_label;
    batch.analyzed_max_range_km = max_range_km;
    batch.depth_reports.reserve(target_depths_m.size());

    for (double target_depth_m : target_depths_m)
    {
        if (!std::isfinite(target_depth_m) || target_depth_m < 0.0)
        {
            batch.diagnostics.push_back(
                "Skipped invalid target depth: " +
                std::to_string(target_depth_m));
            continue;
        }

        batch.depth_reports.push_back(
            analyze_acoustic_feature_dataset(
                rays,
                waveguides,
                input_label,
                target_depth_m,
                max_range_km,
                options));
    }

    if (batch.depth_reports.empty())
    {
        throw std::runtime_error("No valid target depths were analyzed.");
    }
    return batch;
}

FastHighValueRangeReport analyze_fast_high_value_points(
    const std::vector<AcousticFeatureRayPoint>& points,
    double target_depth_m,
    const AnalyzerOptions& options,
    const std::string& input_label)
{
    if (!std::isfinite(target_depth_m) || target_depth_m < 0.0)
    {
        throw std::runtime_error("Target depth must be a finite non-negative value.");
    }

    const RayMap rays = make_ray_map_from_points(points);
    if (rays.empty())
    {
        throw std::runtime_error("No valid rays found in memory points.");
    }

    const auto summaries = summarize_rays(rays);
    const double max_range_km = resolve_max_range_km(summaries, options);
    return analyze_fast_high_value_dataset(
        rays,
        input_label,
        target_depth_m,
        max_range_km,
        options);
}

FastHighValueRangeReport analyze_fast_high_value_crossings(
    const std::vector<FastTargetDepthCrossing>& crossings,
    double target_depth_m,
    double max_range_km,
    const AnalyzerOptions& options,
    const std::string& input_label)
{
    if (!std::isfinite(target_depth_m) || target_depth_m < 0.0)
    {
        throw std::runtime_error(
            "Target depth must be a finite non-negative value.");
    }
    if (!std::isfinite(max_range_km) || max_range_km < 0.0)
    {
        throw std::runtime_error(
            "Maximum range must be a finite non-negative value.");
    }
    return analyze_fast_crossing_dataset(
        crossings, input_label, target_depth_m, max_range_km, options);
}

AcousticFeatureReport analyze_acoustic_feature_csv(
    const std::string& acoustic_feature_csv,
    double target_depth_m,
    const AnalyzerOptions& options)
{
    const RayMap rays = read_acoustic_feature_csv(acoustic_feature_csv);
    if (rays.empty())
    {
        throw std::runtime_error("No valid rays found in csv.");
    }

    const auto summaries = summarize_rays(rays);
    const double max_range_km = resolve_max_range_km(summaries, options);
    const auto waveguides = options.enable_waveguide_analysis
        ? detect_waveguides(summaries, options)
        : std::vector<WaveguideInfo>{};
    return analyze_acoustic_feature_dataset(
        rays,
        waveguides,
        acoustic_feature_csv,
        target_depth_m,
        max_range_km,
        options);
}

AcousticFeatureBatchReport analyze_acoustic_feature_csv_multi(
    const std::string& acoustic_feature_csv,
    const std::vector<double>& target_depths_m,
    const AnalyzerOptions& options)
{
    if (target_depths_m.empty())
    {
        throw std::runtime_error("No target depths were supplied.");
    }

    const RayMap rays = read_acoustic_feature_csv(acoustic_feature_csv);
    if (rays.empty())
    {
        throw std::runtime_error("No valid rays found in csv.");
    }

    const auto summaries = summarize_rays(rays);
    const double max_range_km = resolve_max_range_km(summaries, options);
    const auto waveguides = options.enable_waveguide_analysis
        ? detect_waveguides(summaries, options)
        : std::vector<WaveguideInfo>{};

    AcousticFeatureBatchReport batch;
    batch.input_csv = acoustic_feature_csv;
    batch.analyzed_max_range_km = max_range_km;
    batch.depth_reports.reserve(target_depths_m.size());

    for (double target_depth_m : target_depths_m)
    {
        if (!std::isfinite(target_depth_m) || target_depth_m < 0.0)
        {
            batch.diagnostics.push_back(
                "Skipped invalid target depth: " +
                std::to_string(target_depth_m));
            continue;
        }

        batch.depth_reports.push_back(
            analyze_acoustic_feature_dataset(
                rays,
                waveguides,
                acoustic_feature_csv,
                target_depth_m,
                max_range_km,
                options));
    }

    if (batch.depth_reports.empty())
    {
        throw std::runtime_error("No valid target depths were analyzed.");
    }
    return batch;
}

std::string report_to_json(const AcousticFeatureReport& report)
{
    std::ostringstream out;
    out << std::fixed << std::setprecision(8);
    out << "{";
    out << "\"schema_version\":\"2.2\"";
    out << ",\"input_csv\":\"" << json_escape(report.input_csv) << "\"";
    out << ",\"target_depth_m\":" << report.target_depth_m;
    out << ",\"analyzed_max_range_km\":" << report.analyzed_max_range_km;

    out << ",\"direct_zone\":";
    append_zone_json(out, report.direct_zone);

    out << ",\"convergence_zones\":[";
    for (size_t i = 0; i < report.convergence_zones.size(); ++i)
    {
        if (i != 0) out << ',';
        out << "{\"range\":";
        append_zone_json(out, report.convergence_zones[i].range);
        out << ",\"geometric_gain_db\":"
            << report.convergence_zones[i].geometric_gain_db
            << ",\"q_focus_score\":"
            << report.convergence_zones[i].q_focus_score
            << ",\"confidence\":"
            << report.convergence_zones[i].confidence
            << "}";
    }
    out << "]";

    out << ",\"bottom_bounce_zones\":[";
    for (size_t i = 0; i < report.bottom_bounce_zones.size(); ++i)
    {
        if (i != 0) out << ',';
        append_zone_json(out, report.bottom_bounce_zones[i]);
    }
    out << "]";

    out << ",\"geometric_shadow_zones\":[";
    for (size_t i = 0; i < report.shadow_zones.size(); ++i)
    {
        if (i != 0) out << ',';
        append_zone_json(out, report.shadow_zones[i]);
    }
    out << "]";

    out << ",\"waveguides\":[";
    for (size_t i = 0; i < report.waveguides.size(); ++i)
    {
        if (i != 0) out << ',';
        const auto& waveguide = report.waveguides[i];
        out << "{\"type\":\"" << json_escape(waveguide.type)
            << "\",\"present\":" << (waveguide.present ? "true" : "false")
            << ",\"confirmed\":" << (waveguide.confirmed ? "true" : "false")
            << ",\"target_depth_covered\":"
            << (waveguide.target_depth_covered ? "true" : "false")
            << ",\"relevant_to_target\":"
            << (waveguide.relevant_to_target ? "true" : "false")
            << ",\"confidence\":" << waveguide.confidence
            << ",\"ray_count\":" << waveguide.ray_count
            << ",\"max_range_km\":" << waveguide.max_range_km
            << ",\"min_depth_m\":" << waveguide.min_depth_m
            << ",\"max_depth_m\":" << waveguide.max_depth_m
            << ",\"evidence\":\"" << json_escape(waveguide.evidence)
            << "\"}";
    }
    out << "]";

    out << ",\"range_phenomenon_table\":[";
    for (size_t i = 0; i < report.range_phenomenon_table.size(); ++i)
    {
        if (i != 0) out << ',';
        const auto& row = report.range_phenomenon_table[i];
        out << "{\"phenomenon\":\"" << json_escape(row.phenomenon)
            << "\",\"phenomenon_zh\":\"" << json_escape(row.phenomenon_zh)
            << "\",\"range\":";
        append_zone_json(out, row.range);
        out << ",\"confidence_hint\":" << row.confidence_hint;
        if (std::isfinite(row.geometric_gain_db))
        {
            out << ",\"geometric_gain_db\":" << row.geometric_gain_db;
        }
        out << ",\"source\":\"" << json_escape(row.source) << "\"}";
    }
    out << "]";

    out << ",\"diagnostics\":[";
    for (size_t i = 0; i < report.diagnostics.size(); ++i)
    {
        if (i != 0) out << ',';
        out << "\"" << json_escape(report.diagnostics[i]) << "\"";
    }
    out << "]";
    out << "}";
    return out.str();
}

std::string batch_report_to_json(const AcousticFeatureBatchReport& report)
{
    std::ostringstream out;
    out << std::fixed << std::setprecision(8);
    out << "{";
    out << "\"schema_version\":\"2.3\"";
    out << ",\"analysis_mode\":\"multi_depth\"";
    out << ",\"input_csv\":\"" << json_escape(report.input_csv) << "\"";
    out << ",\"analyzed_max_range_km\":"
        << report.analyzed_max_range_km;
    out << ",\"depth_count\":" << report.depth_reports.size();

    out << ",\"target_depths_m\":[";
    for (size_t i = 0; i < report.depth_reports.size(); ++i)
    {
        if (i != 0) out << ',';
        out << report.depth_reports[i].target_depth_m;
    }
    out << "]";

    out << ",\"depth_results\":[";
    for (size_t i = 0; i < report.depth_reports.size(); ++i)
    {
        if (i != 0) out << ',';
        out << report_to_json(report.depth_reports[i]);
    }
    out << "]";

    out << ",\"range_phenomenon_table\":[";
    bool first_row = true;
    for (const auto& depth_report : report.depth_reports)
    {
        for (const auto& row : depth_report.range_phenomenon_table)
        {
            if (!first_row) out << ',';
            first_row = false;
            out << "{\"target_depth_m\":"
                << depth_report.target_depth_m
                << ",\"phenomenon\":\"" << json_escape(row.phenomenon)
                << "\",\"phenomenon_zh\":\""
                << json_escape(row.phenomenon_zh)
                << "\",\"range\":";
            append_zone_json(out, row.range);
            out << ",\"confidence_hint\":"
                << row.confidence_hint;
            if (std::isfinite(row.geometric_gain_db))
            {
                out << ",\"geometric_gain_db\":"
                    << row.geometric_gain_db;
            }
            out << ",\"source\":\"depth_results["
                << (&depth_report - report.depth_reports.data())
                << "]." << json_escape(row.source) << "\"}";
        }
    }
    out << "]";

    out << ",\"diagnostics\":[";
    bool first_diag = true;
    for (const auto& diagnostic : report.diagnostics)
    {
        if (!first_diag) out << ',';
        first_diag = false;
        out << "\"" << json_escape(diagnostic) << "\"";
    }
    for (const auto& depth_report : report.depth_reports)
    {
        for (const auto& diagnostic : depth_report.diagnostics)
        {
            if (!first_diag) out << ',';
            first_diag = false;
            out << "\"depth "
                << depth_report.target_depth_m
                << " m: "
                << json_escape(diagnostic) << "\"";
        }
    }
    out << "]";

    out << "}";
    return out.str();
}

std::string fast_high_value_report_to_json(
    const FastHighValueRangeReport& report)
{
    std::ostringstream out;
    out << std::fixed << std::setprecision(8);
    out << "{";
    out << "\"schema_version\":\"fast-high-value-1.0\"";
    out << ",\"analysis_mode\":\"fast_high_value_ranges\"";
    out << ",\"input\":\"" << json_escape(report.input_label) << "\"";
    out << ",\"target_depth_m\":" << report.target_depth_m;
    out << ",\"analyzed_max_range_km\":"
        << report.analyzed_max_range_km;

    out << ",\"direct_sound_range\":";
    append_zone_json(out, report.direct_zone);

    out << ",\"convergence_zone_ranges\":[";
    for (size_t i = 0; i < report.convergence_zones.size(); ++i)
    {
        if (i != 0) out << ',';
        out << "{\"range\":";
        append_zone_json(out, report.convergence_zones[i].range);
        out << ",\"geometric_gain_db\":"
            << report.convergence_zones[i].geometric_gain_db
            << ",\"q_focus_score\":"
            << report.convergence_zones[i].q_focus_score
            << ",\"confidence\":"
            << report.convergence_zones[i].confidence << '}';
    }
    out << ']';

    out << ",\"bottom_bounce_ranges_by_amp\":[";
    for (size_t i = 0; i < report.bottom_bounce_ranges.size(); ++i)
    {
        if (i != 0) out << ',';
        const auto& threshold = report.bottom_bounce_ranges[i];
        out << "{\"condition\":\"amp >= " << threshold.amp_threshold
            << "\",\"amp_threshold\":" << threshold.amp_threshold
            << ",\"overall_range\":";
        append_zone_json(out, threshold.overall_range);
        out << ",\"zones\":[";
        for (size_t j = 0; j < threshold.zones.size(); ++j)
        {
            if (j != 0) out << ',';
            append_zone_json(out, threshold.zones[j]);
        }
        out << "]}";
    }
    out << ']';

    out << ",\"diagnostics\":[";
    for (size_t i = 0; i < report.diagnostics.size(); ++i)
    {
        if (i != 0) out << ',';
        out << '"' << json_escape(report.diagnostics[i]) << '"';
    }
    out << "]}";
    return out.str();
}

FastHighValueRangeVectors make_fast_high_value_range_vectors(
    const FastHighValueRangeReport& report,
    double amp_threshold)
{
    FastHighValueRangeVectors output;

    const auto append_range = [](const RangeZone& source,
                                 std::vector<FastRangeKm>& target) {
        if (source.detected)
        {
            target.push_back(
                FastRangeKm{source.left_range_km, source.right_range_km});
        }
    };

    append_range(report.direct_zone, output.directSoundRanges);
    for (const auto& convergence : report.convergence_zones)
    {
        append_range(convergence.range, output.convergenceZoneRanges);
    }

    const auto threshold = std::find_if(
        report.bottom_bounce_ranges.begin(),
        report.bottom_bounce_ranges.end(),
        [amp_threshold](const AmpThresholdBounceRange& candidate) {
            return std::abs(candidate.amp_threshold - amp_threshold) <= 1.0e-9;
        });
    if (threshold != report.bottom_bounce_ranges.end())
    {
        for (const auto& zone : threshold->zones)
        {
            append_range(zone, output.bottomBounceRanges);
        }

        // 不再用未通过聚类的总包络兜底。边界多途高能区必须真正满足最少
        // 声线数证据，孤立交点不能以 overall_range 重新进入业务输出。
    }

    return output;
}

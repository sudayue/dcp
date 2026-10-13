#pragma once

#include <limits>
#include <string>
#include <vector>

/** @brief 连续距离区域的通用描述，所有距离单位均为 km。 */
struct RangeZone
{
    bool detected = false;           // 是否满足检测条件
    double center_range_km = 0.0;    // 区域中心距离
    double left_range_km = 0.0;      // 左边界，包含
    double right_range_km = 0.0;     // 右边界，包含
    double width_km = 0.0;           // right-left
    int ray_count = 0;               // 支撑该区域的有效声线/交点数量
};

/**
 * @brief 一个会聚区及其几何增益、焦散参考和可信度评价。
 *
 * 会聚区在业务层保留传统名称，内部泛指无海面/海底碰撞的自主折射声线在
 * 目标深度形成的高密度区域。q_focus_score 仅作为焦散证据：接近1表示该区
 * q值相对全部候选更小；连续声道即使该值不高也不会被排除。
 */
struct ConvergenceZone
{
    RangeZone range;
    double geometric_gain_db = 0.0;
    double q_focus_score = 0.0;
    double confidence = 0.0;
};

/**
 * @brief 波导识别结果，仅用于完整声学分析。
 * @note 快速高价值范围接口会关闭波导分析，以降低实时计算开销。
 */
struct WaveguideInfo
{
    std::string type;
    bool present = false;
    bool confirmed = false;
    bool target_depth_covered = false;
    bool relevant_to_target = false;
    double confidence = 0.0;
    int ray_count = 0;
    double max_range_km = 0.0;
    double min_depth_m = 0.0;
    double max_depth_m = 0.0;
    std::string evidence;
};

/** @brief 用于完整报告中统一展示不同声学现象及其距离范围。 */
struct PhenomenonRange
{
    std::string phenomenon;
    std::string phenomenon_zh;
    RangeZone range;
    double confidence_hint = 0.0;
    double geometric_gain_db = std::numeric_limits<double>::quiet_NaN();
    std::string source;
};

/**
 * @brief 从 Bellhop 内存轨迹提取的标准化声学特征点。
 *
 * 分析器只依赖本结构，不直接依赖 Ray2DPoint，因而既可处理内存轨迹，也可处理
 * 旧 CSV。amp 用于边界多途能量筛选，计数与 event_type 用于区分直达、转向和反射。
 */
struct AcousticFeatureRayPoint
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

/**
 * @brief 快速高价值范围使用的目标深度交点。
 *
 * 该结构由 Bellhop 内存轨迹逐根、逐段直接生成，只保存三类范围判定真正需要的
 * 信息。q_scalar、声速和复时延用于复现B型几何高斯束在声线中心处的单声线
 * 相对能量；normalized_effective_amp 是同一测线、同一目标深度内统一归一化的
 * 0~1振幅指标。快速业务不计算二维接收网格，交点数量通常远小于轨迹点数。
 */
struct FastTargetDepthCrossing
{
    int ray_id = -1;
    int angle_index = -1;
    double launch_angle_deg = 0.0;
    double range_km = 0.0;
    double amp = 1.0;
    double q_abs = 0.0;
    double q_scalar = 0.0;
    double sound_speed = 0.0;
    double tau_real = 0.0;
    double tau_imag = 0.0;
    double raw_effective_energy = 0.0;
    double normalized_effective_amp =
        std::numeric_limits<double>::quiet_NaN();
    int vertical_direction = 0;
    int top_bounces = 0;
    int bottom_bounces = 0;
    int turn_count = 0;
};

/** @brief 单个目标深度的完整声学特征报告。 */
struct AcousticFeatureReport
{
    std::string input_csv;
    double target_depth_m = 0.0;
    double analyzed_max_range_km = 0.0;

    RangeZone direct_zone;
    std::vector<ConvergenceZone> convergence_zones;
    std::vector<RangeZone> bottom_bounce_zones;
    std::vector<RangeZone> shadow_zones;
    std::vector<WaveguideInfo> waveguides;
    std::vector<PhenomenonRange> range_phenomenon_table;
    std::vector<std::string> diagnostics;
};

/** @brief 多个目标深度的批量完整报告，复用同一组声线特征点。 */
struct AcousticFeatureBatchReport
{
    std::string input_csv;
    double analyzed_max_range_km = 0.0;
    std::vector<AcousticFeatureReport> depth_reports;
    std::vector<std::string> diagnostics;
};

/**
 * @brief 某个归一化有效振幅下限对应的边界多途高能聚集区结果。
 *
 * 候选允许任意海面/海底反射次数，不再局限于一次海底反射。overall_range
 * 是全部分段的总包络，zones 保留互不连续的实际区间。字段名继续沿用旧接口，
 * 以保证业务层无需修改。
 */
struct AmpThresholdBounceRange
{
    double amp_threshold = 0.0;
    RangeZone overall_range;
    std::vector<RangeZone> zones;
};

/**
 * @brief 面向实时业务的高价值范围分析报告。
 *
 * 与完整 AcousticFeatureReport 相比，该结构有意跳过阴影区和波导诊断，只保留
 * 直达声、无碰撞自主折射会聚区和按有效能量筛选的边界多途聚集区，从而减少
 * 实时计算开销。
 */
struct FastHighValueRangeReport
{
    std::string input_label;
    double target_depth_m = 0.0;
    double analyzed_max_range_km = 0.0;
    RangeZone direct_zone;
    std::vector<ConvergenceZone> convergence_zones;
    std::vector<AmpThresholdBounceRange> bottom_bounce_ranges;
    std::vector<std::string> diagnostics;
};

/**
 * @brief 单个声学区域的左右距离边界，单位 km。
 *
 * 使用具名结构体而不是 std::pair，可避免调用端对 first/second 含义不清以及
 * 某些编译配置下 pair 相关的警告。该结构不包含中心、宽度、增益等非业务字段。
 */
struct FastRangeKm
{
    double leftRangeKm = 0.0;
    double rightRangeKm = 0.0;
};

/**
 * @brief 快速高价值范围的最终内存返回结构。
 *
 * 三个 vector 相互独立：某类区域未检测到时对应 vector 为空。每个元素只保存
 * [leftRangeKm, rightRangeKm]；不会输出 JSON，也不要求调用方解析完整分析报告。
 */
struct FastHighValueRangeVectors
{
    std::vector<FastRangeKm> directSoundRanges;
    std::vector<FastRangeKm> convergenceZoneRanges;
    std::vector<FastRangeKm> bottomBounceRanges;

    // 清空三类范围，供重复使用同一个输出对象时避免残留上一次计算结果。
    void clear()
    {
        directSoundRanges.clear();
        convergenceZoneRanges.clear();
        bottomBounceRanges.clear();
    }
};

/**
 * @brief 声学范围分析参数。
 *
 * 默认值兼顾离线完整分析；快速接口会关闭 enable_waveguide_analysis，并将
 * bottom_bounce_amp_thresholds 改为调用方传入的单个阈值。
 */
struct AnalyzerOptions
{
    // 三类区域具有不同的传播机理，聚类间隔和证据门限必须独立配置。
    double direct_cluster_gap_km = 1.0;      // 直达分支交点聚类间隔
    // <=0 时根据交点距离密度自动识别区内、换序缺口和区间间隔三种尺度；
    // >0 时作为调用方显式指定的固定间隔，主要用于历史结果复现和调试。
    double convergence_cluster_gap_km = 0.0;
    // 最大间隔尺度相对次大尺度至少达到该倍率才允许切分，只有相对含义，
    // 不随计算距离、声线根数或海区改变。
    double convergence_density_separation_ratio = 2.0;
    int min_convergence_ray_count = 1;       // 会聚区最少有效声线数
    double min_convergence_range_km = 2.0;   // 会聚分析起始距离
    double convergence_after_direct_margin_km = 0.25; // 会聚区需晚于直达区的余量

    double shadow_gap_km = 2.0;           // 判定阴影区的最小连续空缺长度
    double maximum_range_km = 0.0;        // <=0 时从输入轨迹自动确定分析上限
    double energy_bin_width_km = 0.25;    // 几何能量统计距离门宽度
    double shadow_energy_fraction = 0.01; // 低于峰值该比例时作为阴影候选
    double direct_reach_quantile = 0.50;  // 直达声最远距离采用的分位数

    // 边界多途高能区采用独立的距离聚类和多声线证据，任何参数调整都不影响会聚区。
    // 与会聚区完全独立。<=0 时自动识别距离密度尺度，>0 时显式覆盖。
    double bottom_bounce_cluster_gap_km = 0.0;
    double bottom_bounce_density_separation_ratio = 2.0;
    double min_bottom_bounce_range_km = 2.0;   // 边界多途分析起始距离
    double min_bottom_bounce_width_km = 0.5;   // 边界多途区最小输出宽度
    int min_bottom_bounce_ray_count = 3;
    // 起伏地形会打乱发射角与到达距离的单调关系，默认不再把连续角度编号
    // 作为硬门限；设为2或更大时可恢复历史连续角度证据检查。
    int min_bottom_bounce_adjacent_ray_count = 0;
    double bottom_bounce_gap_multiplier = 3.0; // 旧接口兼容字段，自动密度模式不再使用

    double surface_duct_max_depth_m =
        std::numeric_limits<double>::quiet_NaN();
    double deep_channel_min_depth_m =
        std::numeric_limits<double>::quiet_NaN();
    double deep_channel_max_depth_m =
        std::numeric_limits<double>::quiet_NaN();

    double min_waveguide_range_km = 10.0; // 确认波导所需最小持续距离
    int min_waveguide_ray_count = 1;      // 确认波导所需最少声线数
    bool enable_waveguide_analysis = true;// 快速实时接口会设为 false
    // 边界多途高能区0~1归一化有效振幅下限；B型快速内存路径使用
    // normalized_effective_amp，旧特征点路径在该值不可用时兼容使用累计反射 amp。
    std::vector<double> bottom_bounce_amp_thresholds = {1.0, 0.9, 0.8, 0.7};
};

AcousticFeatureReport analyze_acoustic_feature_points(
    const std::vector<AcousticFeatureRayPoint>& points,
    double target_depth_m,
    const AnalyzerOptions& options = AnalyzerOptions{},
    const std::string& input_label = "memory");

AcousticFeatureBatchReport analyze_acoustic_feature_points_multi(
    const std::vector<AcousticFeatureRayPoint>& points,
    const std::vector<double>& target_depths_m,
    const AnalyzerOptions& options = AnalyzerOptions{},
    const std::string& input_label = "memory");

/**
 * @brief 从内存声线点生成快速高价值范围报告。
 *
 * 输入通常来自 bhc_interface::collectAcousticFeatureRayPoints()。该函数不读取
 * CSV，且强制采用快速分析边界，不执行完整波导诊断。
 */
FastHighValueRangeReport analyze_fast_high_value_points(
    const std::vector<AcousticFeatureRayPoint>& points,
    double target_depth_m,
    const AnalyzerOptions& options = AnalyzerOptions{},
    const std::string& input_label = "memory_fast");

/**
 * @brief 直接分析 Bellhop 内存中预先求得的目标深度交点。
 *
 * direct 从无边界反射且 turn_count<=1 的最早交点中提取最近连续分支；
 * convergence 使用该分支之后、turn_count>0 的无边界目标深度交点，并综合
 * 反转阶次、自适应密度和相对q焦散证据。因此第一次深折射返回和连续声道
 * 覆盖均可进入会聚区，同时与直达范围保持互斥。反弹区允许任意边界反射次数，
 * 要求有效能量达标并满足 AnalyzerOptions 中的多声线证据。
 */
FastHighValueRangeReport analyze_fast_high_value_crossings(
    const std::vector<FastTargetDepthCrossing>& crossings,
    double target_depth_m,
    double max_range_km,
    const AnalyzerOptions& options = AnalyzerOptions{},
    const std::string& input_label = "bellhop_target_crossings");

AcousticFeatureReport analyze_acoustic_feature_csv(
    const std::string& acoustic_feature_csv,
    double target_depth_m,
    const AnalyzerOptions& options = AnalyzerOptions{});

AcousticFeatureBatchReport analyze_acoustic_feature_csv_multi(
    const std::string& acoustic_feature_csv,
    const std::vector<double>& target_depths_m,
    const AnalyzerOptions& options = AnalyzerOptions{});

std::string report_to_json(const AcousticFeatureReport& report);

std::string batch_report_to_json(const AcousticFeatureBatchReport& report);

std::string fast_high_value_report_to_json(
    const FastHighValueRangeReport& report);

/**
 * @brief 将内部详细报告压缩为业务所需的三个范围 vector。
 * @param report 快速分析报告。
 * @param amp_threshold 边界多途高能区归一化有效振幅下限，取值范围为0~1。
 */
FastHighValueRangeVectors make_fast_high_value_range_vectors(
    const FastHighValueRangeReport& report,
    double amp_threshold);

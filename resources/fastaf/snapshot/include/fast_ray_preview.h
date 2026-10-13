#ifndef FAST_RAY_PREVIEW_H
#define FAST_RAY_PREVIEW_H

#include <string>
#include <vector>

/**
 * @brief 轻量化声线显示参数。
 *
 * 该模块面向前端轨迹预览，不计算传播损失、到达结构或完整动态射线量。
 * 它根据声速剖面进行低采样追迹，并最终只输出水平距离 x 和深度 y。
 */
struct FastRayPreviewOptions {
    double source_depth_m = -1.0;   // <0 时使用配置中的第一个声源深度，m
    double water_depth_m = -1.0;    // <0 时使用配置的海底深度，m
    double max_range_km = 100.0;    // 预览最大水平距离，km
    double angle_min_deg = -30.0;   // 最小出射角，deg
    double angle_max_deg = 30.0;    // 最大出射角，deg
    int num_rays = 30;              // 显示声线数量，不要求等于声场计算声线数
    double step_m = 100.0;          // 轻量追迹步长，m；越大越快但轨迹越稀疏
    int max_points_per_ray = 800;   // 每根声线最多保留的显示点数
    int point_stride = 1;           // 输出抽样间隔，1 表示保留每个计算点
    bool reflect_surface = true;    // 是否显示海面反射后的轨迹
    bool reflect_bottom = true;     // 是否显示海底反射后的轨迹
};

/** @brief 单根轻量化声线，仅保存前端绘图所需的 x/y 坐标。 */
struct FastRayPreviewRay {
    double angle_deg = 0.0;          // 本声线出射角，deg
    std::vector<float> range_km;     // 水平坐标序列，km
    std::vector<float> depth_m;      // 深度坐标序列，m，与 range_km 等长
};

/** @brief 一次轻量化预览结果及其实际采用的范围参数。 */
struct FastRayPreviewResult {
    double source_depth_m = 0.0;     // 实际使用的声源深度，m
    double water_depth_m = 0.0;      // 实际使用的水深，m
    double max_range_km = 0.0;       // 实际预览距离，km
    std::vector<FastRayPreviewRay> rays; // 按出射角排列的轻量轨迹
};

/**
 * @brief 根据一维声速剖面计算轻量化声线轨迹。
 * @param depth_m 声速剖面深度，m，需与 sound_speed_mps 等长。
 * @param sound_speed_mps 对应深度处声速，m/s。
 * @param options 预览采样和反射控制参数。
 * @return 内存中的 x/y 轨迹；不修改 bhc_output，也不运行完整 Bellhop。
 */
FastRayPreviewResult CalculateFastRayPreview(
    const std::vector<double> &depth_m,
    const std::vector<double> &sound_speed_mps,
    const FastRayPreviewOptions &options);

/**
 * @brief 按普通声线前端可复用的文本分隔方式写出轻量轨迹。
 *
 * 坐标数据行只包含 x(km) 和 y(m)，不输出幅度、相位、碰撞次数等无关量。
 */
void WriteFastRayPreviewText(
    const FastRayPreviewResult &result,
    const std::string &output_path);

#endif // FAST_RAY_PREVIEW_H

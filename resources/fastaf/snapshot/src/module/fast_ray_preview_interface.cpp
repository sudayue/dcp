#include "bhc_interface.h"

#include <algorithm>
#include <stdexcept>
#include <vector>

namespace {

std::vector<double> EigenVectorToStd(const VectorXd &values)
{
    std::vector<double> out(static_cast<size_t>(values.size()));
    for (int i = 0; i < values.size(); ++i) {
        out[static_cast<size_t>(i)] = values(i);
    }
    return out;
}

double ResolveWaterDepth(const parameters &params, const std::vector<double> &depth_m)
{
    if (params.Bdry && params.Bdry->Bot.HS.Depth > 0.0) {
        return params.Bdry->Bot.HS.Depth;
    }
    if (!depth_m.empty()) {
        return depth_m.back();
    }
    return 0.0;
}

double ResolveSourceDepth(const parameters &params, double requested_depth)
{
    if (requested_depth >= 0.0) {
        return requested_depth;
    }
    if (params.Pos && params.Pos->Sz.size() > 0) {
        return params.Pos->Sz(0);
    }
    return 100.0;
}

} // namespace

FastRayPreviewResult bhc_interface::calculateFastRayPreview(
    FastRayPreviewOptions options) const
{
    const auto &params = this->getParams_const();
    if (!params.SSP || params.SSP->z.size() < 2 || params.SSP->alphaR.size() < 2) {
        throw std::runtime_error("Fast ray preview requires a 1D sound speed profile.");
    }

    const std::vector<double> depth_m = EigenVectorToStd(params.SSP->z);
    const std::vector<double> speed_mps = EigenVectorToStd(params.SSP->alphaR);

    // 调用方未显式给出水深/声源深度时，从当前 Bellhop 配置解析默认值；
    // 仅借用配置参数，不会执行 runRay/runField，也不会覆盖已有 bhc_output。
    options.water_depth_m = options.water_depth_m > 0.0
        ? options.water_depth_m
        : ResolveWaterDepth(params, depth_m);
    options.source_depth_m = ResolveSourceDepth(params, options.source_depth_m);

    return CalculateFastRayPreview(depth_m, speed_mps, options);
}

void bhc_interface::exportFastRayPreview(
    const std::string &filename,
    const std::string &cntStr,
    FastRayPreviewOptions options) const
{
    const auto result = this->calculateFastRayPreview(options);
    WriteFastRayPreviewText(
        result, filename + "_ResRay_" + cntStr + ".txt");
}

#include "Boundary.h"

namespace dcp::acoustic::engine {

void ComputeBdryTangentNormal(EngineParameters& params)
{
    for (int i = 0; i < params.natiPts - 1; i++) {
        params.top(i).t(0) = params.top(i + 1).x(0) - params.top(i).x(0);
        params.top(i).t(1) = params.top(i + 1).x(1) - params.top(i).x(1);
        params.top(i).dx = params.top(i).t(1) / params.top(i).t(0);
        params.top(i).len = std::sqrt(std::pow(params.top(i).t(0), 2) + std::pow(params.top(i).t(1), 2));
        params.top(i).t(0) /= params.top(i).len;
        params.top(i).t(1) /= params.top(i).len;
        params.top(i).n(0) = +params.top(i).t(1);
        params.top(i).n(1) = -params.top(i).t(0);
    }

    if (IsCurve(params.atiType)) {
        for (int i = 1; i < params.natiPts - 1; i++) {
            const float sss = 0.5;
            params.top(i).nodet(0) = (1.0 - sss) * params.top(i - 1).t(0) + sss * params.top(i).t(0);
            params.top(i).nodet(1) = (1.0 - sss) * params.top(i - 1).t(1) + sss * params.top(i).t(1);
            params.top(i).noden(0) = +params.top(i).nodet(1);
            params.top(i).noden(1) = -params.top(i).nodet(0);
        }
        params.top(0).nodet(0) = 1.0;
        params.top(0).nodet(1) = 0.0;
        params.top(params.natiPts - 1).nodet(0) = 1.0;
        params.top(params.natiPts - 1).nodet(1) = 0.0;
        params.top(0).noden(0) = +0.0;
        params.top(0).noden(1) = -1.0;
        params.top(params.natiPts - 1).nodet(0) = +0.0;
        params.top(params.natiPts - 1).nodet(1) = -1.0;

        VectorXd phi(params.natiPts);

        for (int i = 0; i < params.natiPts; i++) {
            phi(i) = std::atan2(params.top(i).nodet(1), params.top(i).nodet(0));
            if (i >= 1) {
                params.top(i - 1).kappa = (phi(i) - phi(i - 1)) / params.top(i - 1).len;
                params.top(i - 1).dxx =
                    (params.top(i).dx - params.top(i - 1).dx) / (params.top(i).x(0) - params.top(i - 1).x(0));
                params.top(i - 1).dss = params.top(i - 1).dxx * std::pow(params.top(i - 1).t(0), 3);
                params.top(i - 1).kappa = params.top(i - 1).dss;
            }
        }
    } else {
        for (int i = 0; i < params.natiPts; i++) {
            params.top(i).kappa = 0.0;
        }
    }

    for (int i = 0; i < params.nbtyPts - 1; i++) {
        params.bot(i).t(0) = params.bot(i + 1).x(0) - params.bot(i).x(0);
        params.bot(i).t(1) = params.bot(i + 1).x(1) - params.bot(i).x(1);
        params.bot(i).dx = params.bot(i).t(1) / params.bot(i).t(0);
        params.bot(i).len = std::sqrt(std::pow(params.bot(i).t(0), 2) + std::pow(params.bot(i).t(1), 2));
        params.bot(i).t(0) /= params.bot(i).len;
        params.bot(i).t(1) /= params.bot(i).len;
        params.bot(i).n(0) = -params.bot(i).t(1);
        params.bot(i).n(1) = +params.bot(i).t(0);
    }
    if (IsCurve(params.btyType)) {
        for (int i = 1; i < params.nbtyPts - 1; i++) {
            const float sss = 0.5;
            params.bot(i).nodet(0) = (1.0 - sss) * params.bot(i - 1).t(0) + sss * params.bot(i).t(0);
            params.bot(i).nodet(1) = (1.0 - sss) * params.bot(i - 1).t(1) + sss * params.bot(i).t(1);
            params.bot(i).noden(0) = -params.bot(i).nodet(1);
            params.bot(i).noden(1) = +params.bot(i).nodet(0);
        }
        params.bot(0).nodet(0) = 1.0;
        params.bot(0).nodet(1) = 0.0;
        params.bot(params.nbtyPts - 1).nodet(0) = 1.0;
        params.bot(params.nbtyPts - 1).nodet(1) = 0.0;
        params.bot(0).noden(0) = -0.0;
        params.bot(0).noden(1) = +1.0;
        params.bot(params.nbtyPts - 1).nodet(0) = -0.0;
        params.bot(params.nbtyPts - 1).nodet(1) = +1.0;
        VectorXd phi(params.nbtyPts);

        for (int i = 0; i < params.nbtyPts; i++) {
            phi(i) = std::atan2(params.bot(i).nodet(1), params.bot(i).nodet(0));
            if (i >= 1) {
                params.bot(i - 1).kappa = (phi(i) - phi(i - 1)) / params.bot(i - 1).len;
                params.bot(i - 1).dxx =
                    (params.bot(i).dx - params.bot(i - 1).dx) / (params.bot(i).x(0) - params.bot(i - 1).x(0));
                params.bot(i - 1).dss = params.bot(i - 1).dxx * std::pow(params.bot(i - 1).t(0), 3);
                params.bot(i - 1).kappa = params.bot(i - 1).dss;
            }
        }
    } else {
        for (int i = 0; i < params.nbtyPts; i++) {
            params.bot(i).kappa = 0.0;
        }
    }
}

void GetTopSeg(const EngineParameters& params, double r, int& i, Vector2d& rTopSeg)
{
    i = 0;

    while (r > params.top(i).x(0)) {
        i++;
        if (i >= params.natiPts - 1)
            break;
    }
    i--;
    if (i >= 0 && i < params.natiPts - 1) {
        rTopSeg(0) = params.top(i).x(0);
        rTopSeg(1) = params.top(i + 1).x(0);
    } else {
        throw std::runtime_error("Boundary 数值计算出现无效状态");
    }
}

void GetBotSeg(const EngineParameters& params, double r, int& i, Vector2d& rBotSeg)
{
    i = 0;
    while (r > params.bot(i).x(0)) {
        i++;
        if (i >= params.nbtyPts - 1)
            break;
    }
    i--;
    if (i >= 0 && i < params.nbtyPts - 1) {
        rBotSeg(0) = params.bot(i).x(0);
        rBotSeg(1) = params.bot(i + 1).x(0);

    } else {
        throw std::runtime_error("Boundary 数值计算出现无效状态");
    }
}

bool IsLong(const BoundaryShapeMode& bdryType)
{
    return bdryType == BoundaryShapeMode::kCurveLong || bdryType == BoundaryShapeMode::kLinearLong;
}
bool IsShort(const BoundaryShapeMode& bdryType)
{
    return bdryType == BoundaryShapeMode::kCurveShort || bdryType == BoundaryShapeMode::kLinearShort;
}
bool IsCurve(const BoundaryShapeMode& bdryType)
{
    return bdryType == BoundaryShapeMode::kCurveLong || bdryType == BoundaryShapeMode::kCurveShort;
}
bool IsLinear(const BoundaryShapeMode& bdryType)
{
    return bdryType == BoundaryShapeMode::kLinearLong || bdryType == BoundaryShapeMode::kLinearShort;
}
}  // namespace dcp::acoustic::engine

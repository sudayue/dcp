
#include "CalculationPlan.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace dcp::acoustic {
CalculationPlan::CalculationPlan(CalculationParameters parameters)
    : m_parameters(std::move(parameters))
{
}
CalculationMode CalculationPlan::Mode() const
{
    if (std::holds_alternative<SingleSource>(m_parameters.sources)) {
        return CalculationMode::kSingle;
    }
    if (std::holds_alternative<ActSources>(m_parameters.sources)) {
        return CalculationMode::kAct;
    }
    return CalculationMode::kMix;
}
std::variant<CalculationPlan, InputFailure> PlanCalculation(CalculationParameters request)
{
    if (!std::isfinite(request.longitudeDeg) || request.longitudeDeg < -180.0 || request.longitudeDeg > 360.0 ||
        !std::isfinite(request.latitudeDeg) || std::abs(request.latitudeDeg) > 90.0 ||
        !std::isfinite(request.frequencyHz) || request.frequencyHz <= 0.0 || request.frequencyHz > 1000000.0 ||
        !std::isfinite(request.maxRangeM) || request.maxRangeM <= 0.0 || request.maxRangeM > 1000000.0 ||
        !std::isfinite(request.rangeStepM) || request.rangeStepM <= 0.0 || !std::isfinite(request.depthStepM) ||
        request.depthStepM <= 0.0 || request.bearingsDeg.empty() || request.bearingsDeg.size() > 64 ||
        !std::all_of(request.bearingsDeg.begin(), request.bearingsDeg.end(), [](double value) {
            return std::isfinite(value);
        })) {
        return InputFailure{"坐标、频率、范围、网格或方位数量无效；首期最多 64 个方位"};
    }
    CalculationPlan plan(std::move(request));
    const auto& sources = plan.Parameters().sources;
    if (const auto* single = std::get_if<SingleSource>(&sources)) {
        plan.m_sources = {{SourceRole::kSingle, single->sourceDepthM}};
    } else if (const auto* act = std::get_if<ActSources>(&sources)) {
        plan.m_sources = {{SourceRole::kTransmit, act->transmitDepthM}, {SourceRole::kReceive, act->receiveDepthM}};
    } else {
        const auto& mix = std::get<MixSources>(sources);
        plan.m_sources = {{SourceRole::kTransmit, mix.transmitDepthM}, {SourceRole::kReceive, mix.receiveDepthM}};
    }
    const auto validDepth = [](double value) { return std::isfinite(value) && value > 0.0 && value <= 100000.0; };
    if (!std::all_of(plan.m_sources.begin(), plan.m_sources.end(), [&](const auto& source) {
            return validDepth(source.sourceDepthM);
        })) {
        return InputFailure{"声源角色深度无效"};
    }
    if (const auto failure = InputContract::CheckParameters(plan.Parameters().solver)) {
        return *failure;
    }
    return plan;
}

}  // namespace dcp::acoustic

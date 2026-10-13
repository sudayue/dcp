
#include "CalculationPlan.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace dcp::acoustic_plugin {
using acoustic::CalculationMode;
using acoustic::InputContract;
using acoustic::InputFailure;
using acoustic::SourceRole;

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
    if (!std::isfinite(request.longitude) || request.longitude < -180.0 || request.longitude > 360.0 ||
        !std::isfinite(request.latitude) || std::abs(request.latitude) > 90.0 || !std::isfinite(request.frequency) ||
        request.frequency <= 0.0 || request.frequency > 1000000.0 || !std::isfinite(request.maxRange) ||
        request.maxRange <= 0.0 || request.maxRange > 1000000.0 || !std::isfinite(request.rangeStep) ||
        request.rangeStep <= 0.0 || !std::isfinite(request.depthStep) || request.depthStep <= 0.0 ||
        request.bearings.empty() || request.bearings.size() > 64 ||
        !std::all_of(request.bearings.begin(), request.bearings.end(), [](double value) {
            return std::isfinite(value);
        })) {
        return InputFailure{"坐标、频率、范围、网格或方位数量无效；首期最多 64 个方位"};
    }
    CalculationPlan plan(std::move(request));
    const auto& sources = plan.Parameters().sources;
    if (const auto* single = std::get_if<SingleSource>(&sources)) {
        plan.m_sources = {{SourceRole::kSingle, single->sourceDepth}};
    } else if (const auto* act = std::get_if<ActSources>(&sources)) {
        plan.m_sources = {{SourceRole::kTransmit, act->transmitDepth}, {SourceRole::kReceive, act->receiveDepth}};
    } else {
        const auto& mix = std::get<MixSources>(sources);
        plan.m_sources = {{SourceRole::kTransmit, mix.transmitDepth}, {SourceRole::kReceive, mix.receiveDepth}};
    }
    const auto validDepth = [](double value) { return std::isfinite(value) && value > 0.0 && value <= 100000.0; };
    if (!std::all_of(plan.m_sources.begin(), plan.m_sources.end(), [&](const auto& source) {
            return validDepth(source.sourceDepth);
        })) {
        return InputFailure{"声源角色深度无效"};
    }
    if (const auto failure = InputContract::CheckParameters(plan.Parameters().solver)) {
        return *failure;
    }
    return plan;
}

}  // namespace dcp::acoustic_plugin

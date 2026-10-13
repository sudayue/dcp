#ifndef DCP_ACOUSTIC_PLUGIN_CALCULATION_PLAN_H
#define DCP_ACOUSTIC_PLUGIN_CALCULATION_PLAN_H

#include <cstddef>
#include <variant>
#include <vector>

#include "acoustic/Acoustic.h"
#include "request/CalculationParameters.h"

namespace dcp::acoustic_plugin {
struct PlannedSource
{
    acoustic::SourceRole sourceRole;
    double sourceDepth;  ///< 单位：m。
};
/** @brief 有效数值配置与角色策略；仅 PlanCalculation 能建立，不包含环境或任务身份。 */
class CalculationPlan
{
public:
    const CalculationParameters& Parameters() const { return m_parameters; }
    const std::vector<PlannedSource>& Sources() const { return m_sources; }
    std::size_t SectionCount() const { return m_parameters.bearings.size(); }
    std::size_t TaskCount() const { return SectionCount() * m_sources.size(); }
    bool ApplyObservation() const { return Mode() != acoustic::CalculationMode::kSingle; }
    acoustic::CalculationMode Mode() const;

private:
    friend class AcousticCase;
    explicit CalculationPlan(CalculationParameters parameters);
    friend std::variant<CalculationPlan, acoustic::InputFailure> PlanCalculation(CalculationParameters parameters);
    CalculationParameters m_parameters;
    std::vector<PlannedSource> m_sources;
};
/** @brief 校验数值与求解支持矩阵，保留方位顺序和重复值；失败不返回部分计划。 */
std::variant<CalculationPlan, acoustic::InputFailure> PlanCalculation(CalculationParameters parameters);
}  // namespace dcp::acoustic_plugin

#endif  // DCP_ACOUSTIC_PLUGIN_CALCULATION_PLAN_H

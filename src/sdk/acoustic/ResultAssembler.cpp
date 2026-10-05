#include "ResultAssembler.h"

#include <utility>

namespace dcp::acoustic {
std::optional<CalculationError> AcceptSectionResult(
    SectionResultMessage result, const ExpectedSection& expected, std::optional<SectionResultMessage>& accepted
)
{
    if (accepted) {
        return CalculationError{CalculationErrorCode::kProtocol, "声场结果重复到达已接收角色"};
    }
    const auto& actual = result.identity;
    const auto& identity = expected.identity;
    if (actual.calculationId != identity.calculationId || actual.taskId != identity.taskId ||
        actual.sectionIndex != identity.sectionIndex || actual.sourceRole != identity.sourceRole ||
        actual.bearingDeg != identity.bearingDeg) {
        return CalculationError{CalculationErrorCode::kProtocol, "声场结果的任务或角色关联不一致"};
    }
    if (const auto failure = CheckSectionResult(result.output, expected.physical)) {
        return CalculationError{CalculationErrorCode::kProtocol, failure->message};
    }
    accepted = std::move(result);
    return std::nullopt;
}
std::variant<TlResult, CalculationError> AssembleResults(
    std::string calculationId, ImplementationInfo implementation,
    std::vector<std::optional<SectionResultMessage>> results, const CalculationPlan& plan
)
{
    if (results.size() != plan.TaskCount()) {
        return CalculationError{CalculationErrorCode::kProtocol, "声场结果数量不完整"};
    }
    TlResult output;
    output.calculationId = std::move(calculationId);
    output.mode = plan.Mode();
    output.implementation = std::move(implementation);
    output.sections.reserve(plan.SectionCount());
    const auto sourceCount = plan.Sources().size();
    for (std::size_t index = 0; index < plan.SectionCount(); ++index) {
        auto& first = results[index * sourceCount];
        if (!first) {
            return CalculationError{CalculationErrorCode::kProtocol, "汇总缺少必需声源角色"};
        }
        const auto bearing = plan.Parameters().bearingsDeg[index];
        if (sourceCount == 1) {
            output.sections.push_back(ComposeSection(bearing, std::move(first->output)));
        } else {
            auto& second = results[index * sourceCount + 1];
            if (!second) {
                return CalculationError{CalculationErrorCode::kProtocol, "汇总缺少接收声源角色"};
            }
            auto composed = ComposeSection(bearing, std::move(first->output), std::move(second->output));
            if (const auto* failure = std::get_if<ResultFailure>(&composed)) {
                return CalculationError{CalculationErrorCode::kProtocol, failure->message};
            }
            output.sections.push_back(std::get<TlSection>(std::move(composed)));
        }
    }
    return output;
}
}  // namespace dcp::acoustic

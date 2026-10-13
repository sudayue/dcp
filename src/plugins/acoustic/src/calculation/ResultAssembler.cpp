
#include "ResultAssembler.h"

#include <utility>

namespace dcp::acoustic_plugin {
using acoustic::CheckSectionResult;
using acoustic::CompletedResult;
using acoustic::ComposeSection;
using acoustic::ImplementationInfo;
using acoustic::ResultFailure;
using acoustic::SectionResultMessage;
using acoustic::TlSection;

std::optional<ResultFailure> AcceptSectionResult(
    SectionResultMessage result, const ExpectedSection& expected, std::optional<SectionResultMessage>& accepted
)
{
    if (accepted) {
        return ResultFailure{"声场结果重复到达已接收角色"};
    }
    if (result.identity != expected.identity) {
        return ResultFailure{"声场结果的任务或角色关联不一致"};
    }
    if (const auto failure = CheckSectionResult(result.output, expected.physical)) {
        return failure;
    }
    accepted = std::move(result);
    return std::nullopt;
}
std::variant<CompletedResult, ResultFailure> AssembleResults(
    std::string calculationId, ImplementationInfo implementation,
    std::vector<std::optional<SectionResultMessage>> results, const CalculationPlan& plan
)
{
    if (results.size() != plan.TaskCount()) {
        return ResultFailure{"声场结果数量不完整"};
    }
    CompletedResult output;
    output.calculationId = std::move(calculationId);
    output.mode = plan.Mode();
    output.implementation = std::move(implementation);
    output.sections.reserve(plan.SectionCount());
    const auto sourceCount = plan.Sources().size();
    for (std::size_t index = 0; index < plan.SectionCount(); ++index) {
        auto& first = results[index * sourceCount];
        if (!first) {
            return ResultFailure{"汇总缺少必需声源角色"};
        }
        const auto bearing = plan.Parameters().bearings[index];
        if (sourceCount == 1) {
            output.sections.push_back(ComposeSection(bearing, std::move(first->output)));
        } else {
            auto& second = results[index * sourceCount + 1];
            if (!second) {
                return ResultFailure{"汇总缺少接收声源角色"};
            }
            auto composed = ComposeSection(bearing, std::move(first->output), std::move(second->output));
            if (const auto* failure = std::get_if<ResultFailure>(&composed)) {
                return *failure;
            }
            output.sections.push_back(std::get<TlSection>(std::move(composed)));
        }
    }
    return output;
}
}  // namespace dcp::acoustic_plugin

#ifndef DCP_ACOUSTIC_RESULT_ASSEMBLER_H
#define DCP_ACOUSTIC_RESULT_ASSEMBLER_H

#include <optional>
#include <variant>
#include <vector>

#include "Protocol/Acoustic/SectionMessages.h"
#include "TaskPlanner.h"
#include "dcp/acoustic/CalculationError.h"
#include "dcp/acoustic/TlResult.h"

namespace dcp::acoustic {
/** @brief 网络结果所需的关联与数值合同，省去已派发环境矩阵的保留。 */
struct ExpectedSection
{
    std::string calculationId;
    std::string taskId;
    std::size_t sectionIndex;
    SourceRole sourceRole;
    double bearingDeg;
    double frequencyHz;
    double sourceDepthM;
    ReceiverGrid grid;
    SolverParameters effectiveParameters;
    std::vector<DataSourceRecord> provenance;
    std::string preparationRule;
    std::vector<std::string> warnings;
};
/** @brief 校验回执并接管到会话拥有的槽位；重复或不匹配时不覆盖原值。 */
std::optional<CalculationError> AcceptSectionResult(
    SectionResultMessage result, const ExpectedSection& expected, std::optional<SectionResultMessage>& accepted
);
/** @brief 按任务关联归位；配对只在相同实际网格与来源下逐点平均，缺失/重复返回失败。 */
std::variant<TlResult, CalculationError> AssembleResults(
    std::string calculationId, CalculationMode mode, ImplementationInfo implementation,
    std::vector<SectionResultMessage> results, const TaskPlan& plan
);
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_RESULT_ASSEMBLER_H

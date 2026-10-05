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
/** @brief 消费按计划索引的已接收槽位；缺失或配对差异返回失败。
 * @note 非空槽位已通过 DecodeResult 和 AcceptSectionResult，plan 来自成功的 PlanTasks。 */
std::variant<TlResult, CalculationError> AssembleResults(
    std::string calculationId, CalculationMode mode, ImplementationInfo implementation,
    std::vector<std::optional<SectionResultMessage>> results, const TaskPlan& plan
);
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_RESULT_ASSEMBLER_H

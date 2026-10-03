#ifndef DCP_ACOUSTIC_RESULT_ASSEMBLER_H
#define DCP_ACOUSTIC_RESULT_ASSEMBLER_H

#include <optional>
#include <variant>
#include <vector>

#include "acoustic/SectionResult.h"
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
    SolverParameters solver;
    std::vector<DataSourceRecord> provenance;
    std::string preparationRule;
    std::vector<std::string> warnings;
};
ExpectedSection ExpectSection(const SectionTask& task);
std::optional<CalculationError> ValidateSectionResult(const SectionResult& result, const ExpectedSection& expected);
/** @brief 按任务关联归位；配对只在相同实际网格与来源下逐点平均，缺失/重复返回失败。 */
std::variant<TlResult, CalculationError> AssembleResults(std::string calculationId, CalculationMode mode,
                                                         ImplementationInfo implementation,
                                                         std::vector<SectionResult> results, std::size_t sectionCount);
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_RESULT_ASSEMBLER_H

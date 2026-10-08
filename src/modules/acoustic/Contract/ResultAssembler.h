#ifndef DCP_ACOUSTIC_RESULT_ASSEMBLER_H
#define DCP_ACOUSTIC_RESULT_ASSEMBLER_H

#include <optional>
#include <variant>
#include <vector>

#include "acoustic/Contract/CalculationError.h"
#include "acoustic/Contract/SectionMessages.h"
#include "acoustic/Contract/TlResult.h"

namespace dcp::acoustic {
/** @brief 会话关联与纯物理合同；不保留已派发环境矩阵。 */
struct ExpectedSection
{
    SectionIdentity identity;
    SectionResultContract physical;
};
/** @brief 校验身份与物理合同，再接管槽位；失败和重复回执均不改变槽位。 */
std::optional<CalculationError> AcceptSectionResult(
    SectionResultMessage result, const ExpectedSection& expected, std::optional<SectionResultMessage>& accepted
);
/** @brief 消费已校验槽位，检查完整性并按计划顺序调用业务合成。 */
std::variant<TlResult, CalculationError> AssembleResults(
    std::string calculationId, ImplementationInfo implementation,
    std::vector<std::optional<SectionResultMessage>> results, const CalculationPlan& plan
);
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_RESULT_ASSEMBLER_H

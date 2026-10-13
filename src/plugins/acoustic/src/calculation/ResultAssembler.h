#ifndef DCP_ACOUSTIC_PLUGIN_RESULT_ASSEMBLER_H
#define DCP_ACOUSTIC_PLUGIN_RESULT_ASSEMBLER_H

#include <optional>
#include <variant>
#include <vector>

#include "CalculationPlan.h"
#include "acoustic/Acoustic.h"
#include "acoustic/AcousticTypes.h"
#include "acoustic_protocol/AcousticProtocol.h"

namespace dcp::acoustic_plugin {
/** @brief 会话关联与纯物理合同；不保留已派发环境矩阵。 */
struct ExpectedSection
{
    acoustic::SectionIdentity identity;
    acoustic::SectionResultContract physical;
};
/** @brief 校验身份与物理合同，再接管槽位；失败和重复回执均不改变槽位。 */
std::optional<acoustic::ResultFailure> AcceptSectionResult(
    acoustic::SectionResultMessage result, const ExpectedSection& expected,
    std::optional<acoustic::SectionResultMessage>& accepted
);
/** @brief 消费已校验槽位，检查完整性并按计划顺序调用业务合成。 */
std::variant<acoustic::CompletedResult, acoustic::ResultFailure> AssembleResults(
    std::string calculationId, acoustic::ImplementationInfo implementation,
    std::vector<std::optional<acoustic::SectionResultMessage>> results, const CalculationPlan& plan
);
}  // namespace dcp::acoustic_plugin

#endif  // DCP_ACOUSTIC_PLUGIN_RESULT_ASSEMBLER_H

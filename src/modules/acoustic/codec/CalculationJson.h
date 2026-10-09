/** @brief 完整JSON请求适配；解析后交付拥有的声学业务值。 */
#ifndef DCP_MODULES_ACOUSTIC_CODEC_CALCULATION_JSON_H
#define DCP_MODULES_ACOUSTIC_CODEC_CALCULATION_JSON_H

#include <string_view>
#include <variant>

#include "MessageLimits.h"
#include "acoustic/Contract/CalculationRequest.h"
#include "acoustic/InputContract.h"

namespace dcp::acoustic {
inline constexpr std::string_view kCalculateOperation = "calculate";
inline constexpr std::string_view kSolveSectionOperation = "solve_section";
inline constexpr std::string_view kCalculationRequestSchema = "acoustic.calculation.request";
inline constexpr std::string_view kCalculationResultSchema = "acoustic.calculation.result";
/** @brief 严格检查字段、单位值和求解支持矩阵；不读文件、不启动任务。 */
std::variant<CalculationRequest, InputFailure> DecodeCalculationRequest(std::string_view bytes);
}  // namespace dcp::acoustic
#endif

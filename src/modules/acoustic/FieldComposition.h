#ifndef DCP_ACOUSTIC_FIELD_COMPOSITION_H
#define DCP_ACOUSTIC_FIELD_COMPOSITION_H

#include <optional>
#include <string>
#include <variant>

#include "PreparationRecord.h"
#include "SectionField.h"
#include "SectionInput.h"
#include "acoustic/Contract/TlSection.h"

namespace dcp::acoustic {
struct SectionOutput
{
    double frequencyHz = 0.0;
    double sourceDepthM = 0.0;
    SectionField field;
    PreparationRecord preparation;
};
struct SectionResultContract
{
    double frequencyHz = 0.0;
    double sourceDepthM = 0.0;
    ReceiverGrid grid;
    SolverParameters effectiveParameters;
    PreparationRecord preparation;
};
struct ResultFailure
{
    std::string message;
};
/** @brief 严格检查实际轴、有效参数、来源顺序与准备记录，不分配场数组。 */
std::optional<ResultFailure> CheckSectionResult(const SectionOutput& result, const SectionResultContract& expected);
/** @brief 消费已校验的单源结果；移动全部场数组，返回值独立拥有数据。 */
TlSection ComposeSection(double bearingDeg, SectionOutput result);
/** @brief 消费已校验的双源结果，配对实际轴及准备记录，复用发射 TL 缓冲原地求 dB 算术平均。 */
std::variant<TlSection, ResultFailure> ComposeSection(double bearingDeg, SectionOutput transmit, SectionOutput receive);
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_FIELD_COMPOSITION_H

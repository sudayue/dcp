#ifndef DCP_ACOUSTIC_PLUGIN_RESULT_ASSEMBLER_H
#define DCP_ACOUSTIC_PLUGIN_RESULT_ASSEMBLER_H

#include <cstddef>
#include <optional>
#include <variant>
#include <vector>

#include "acoustic/Acoustic.h"
#include "acoustic/AcousticResultTypes.h"
#include "acoustic_protocol/AcousticProtocol.h"

namespace dcp::acoustic_plugin {
class AcousticCase;
struct AcousticPropagation;
/** @brief 一个已编码叶的固定业务键与纯物理合同，不保留已派发环境矩阵。 */
struct ExpectedSection
{
    acoustic::SectionKey key;
    acoustic::FieldResultContract physical;
};
/** @brief 一个完整角色场及裁剪前摘要；是否真正求解由摘要effectiveSolver的presence表达。 */
struct CollectedSource
{
    acoustic::SourceSummary summary;
    acoustic::SectionField field;
    acoustic::PreparationRecord preparation;
};
/** @brief 只复制实际声源值；只有已启用阵列才发布展开后的实际阵元。 */
acoustic::Source MakeSource(const acoustic::SectionInput& input);
/** @brief 移动实际轴/TL，保留实际minimum与裁前显示统计，不发布数值临时场的参数占位值。 */
acoustic::FieldResult TakeFieldResult(acoustic::SectionField field);
/** @brief local场的声明角色摘要；不伪造effectiveSolver或远端执行回执。 */
CollectedSource CollectLocalSource(
    acoustic::SourceRole role, acoustic::Source source, acoustic::SectionField field,
    acoustic::PreparationRecord preparation
);
/** @brief 先核对完整键、实际Source/设置/轴/来源，再接管拥有矩阵；失败不交付部分值。 */
std::variant<CollectedSource, acoustic::ResultFailure> AcceptSectionResult(
    acoustic::SectionResult result, const ExpectedSection& expected
);
/** @brief 单工况完整后按RX/TX索引平均、TX轴及公共前缀裁剪；未计算不伪造矩阵或minimum。 */
std::variant<acoustic::CaseResult, acoustic::ResultFailure> AssembleResults(
    const AcousticCase& item, const AcousticPropagation& propagation, std::vector<CollectedSource> results
);
/** @brief 统计仍持有的实际容器capacity，单位字节；加法溢出返回size_t最大值供预算拒绝。 */
std::size_t PreparationMemorySize(const acoustic::PreparationRecord& preparation) noexcept;
std::size_t SourceMemorySize(const acoustic::Source& source) noexcept;
std::size_t FieldMemorySize(const acoustic::SectionField& field) noexcept;
std::size_t FieldMemorySize(const acoustic::FieldResult& field) noexcept;
std::size_t CollectedMemorySize(const CollectedSource& source) noexcept;
std::size_t ResultMemorySize(const acoustic::CalculationResult& result) noexcept;
}  // namespace dcp::acoustic_plugin

#endif  // DCP_ACOUSTIC_PLUGIN_RESULT_ASSEMBLER_H

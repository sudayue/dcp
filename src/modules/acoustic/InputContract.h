#ifndef DCP_ACOUSTIC_INPUT_CONTRACT_H
#define DCP_ACOUSTIC_INPUT_CONTRACT_H

#include <cstddef>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "SectionInput.h"

namespace dcp::acoustic {
inline constexpr std::size_t kMaxAcousticCells = 2 * 1024 * 1024;
struct InputFailure
{
    std::string message;
};
/** @brief 物理校验后的轻量合同；保留原请求，单独记录有效参数与转换预留。 */
struct InputContract
{
    SolverParameters effectiveParameters;
    bool automaticStep = false;
    std::size_t ownedInputBytes = 0;
    std::size_t conversionBytes = 0;

    /** @brief 检查物理值、枚举、维度及覆盖；不分配场数组，失败不返回部分合同。 */
    static std::variant<InputContract, InputFailure> Check(const SectionInput& input);
    /** @brief 按原核的运算顺序生成坐标；单点取起点，非单点强制最后一点为终点。
     * @throws std::invalid_argument 数量为零、超限或坐标无效。
     */
    static std::vector<double> Axis(double start, double end, std::size_t count);
    /** @brief 无额外轴分配地检查实际坐标，采用与 Axis 完全相同的运算顺序。 */
    static bool MatchesAxis(const std::vector<double>& axis, double start, double end, std::size_t count);
    /** @brief 将已检查的原始参数量化一次；接收网格单点时自动步长使用实际起点。
     * @throws std::invalid_argument 自动步长无效。
     */
    static SolverParameters EffectiveParameters(
        const SolverParameters& requested, const ReceiverGrid& grid, bool twoDimensionalSound
    );
    /** @brief 检查一个角色及其阵元相对海面的深度；SDK 在派发任何角色前复用此规则。 */
    static std::optional<InputFailure> CheckSource(
        double depthM, double waterDepthM, const VerticalArrayParameters& array
    );
    /** @brief 半空间材料的有限值、单位范围检查；SDK 可在读取文件前拒绝无效材料。 */
    static bool IsValidMaterial(const BottomMaterial& material);
    /** @brief TL 和两条实际轴的最低字节数；零维度、规模超限或整数溢出返回缺失。 */
    static std::optional<std::size_t> ResultBytes(const ReceiverGrid& grid);
};
}  // namespace dcp::acoustic
#endif  // DCP_ACOUSTIC_INPUT_CONTRACT_H

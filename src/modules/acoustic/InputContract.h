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
/** @brief 物理校验后的有效标量；成功路径不分配，保留原请求并只规范化一次。 */
struct InputContract
{
    double boxRangeM = 0.0;
    double boxDepthM = 0.0;
    double stepM = 0.0;
    double minLaunchAngleDeg = 0.0;
    double maxLaunchAngleDeg = 0.0;
    FieldMode fieldMode = FieldMode::kIncoherent;
    SoundSpeedInterpolation soundSpeedInterpolation = SoundSpeedInterpolation::kLinear;
    bool automaticStep = false;

    /** @brief 检查物理值、枚举、维度及覆盖；不分配场数组，失败不返回部分合同。 */
    static std::variant<InputContract, InputFailure> Check(const SectionInput& input);
    /** @brief 共享求解选项支持矩阵与标量检查；允许零箱体供 SDK 后续按环境补齐。 */
    static std::optional<InputFailure> CheckParameters(const SolverParameters& parameters);
    /** @brief 垂直阵采用相干叠加；其他输入保持请求的声场模式。 */
    static FieldMode EffectiveFieldMode(const SolverParameters& parameters) noexcept;
    /** @brief 按原核的运算顺序生成坐标；单点取起点，非单点强制最后一点为终点。
     * @throws std::invalid_argument 数量为零、超限或坐标无效。
     */
    static std::vector<double> Axis(double start, double end, std::size_t count);
    /** @brief 无额外轴分配地检查实际坐标，采用与 Axis 完全相同的运算顺序。 */
    static bool MatchesAxis(const std::vector<double>& axis, double start, double end, std::size_t count);
    /** @brief 将已确定的有效标量写入自有参数；不重新量化，不改变阵元等容器及其存储。 */
    void ApplyTo(SolverParameters& parameters) const noexcept;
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

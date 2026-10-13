#ifndef DCP_ACOUSTIC_PLUGIN_ACOUSTIC_CASE_H
#define DCP_ACOUSTIC_PLUGIN_ACOUSTIC_CASE_H

#include <cstddef>
#include <optional>
#include <variant>
#include <vector>

#include "CalculationPlan.h"
#include "ResultAssembler.h"

namespace dcp::acoustic_plugin {
struct AcousticPropagation;
struct AcousticTaskParameters;
/** @brief 原第一方向起点的读取值；分支判定发生在求解JSON六位量化之前。 */
struct AcousticOrigin
{
    double soundSpeed = 0.0;  ///< 单位：m/s，NaN保持原分支含义。
    double waterDepth = 0.0;  ///< 单位：米，原读取后的正水深。
};

/** @brief 一个有序工况的值规则及角色结果槽；不保存宿主、RPC、读取会话或共享任务参数副本。 */
class AcousticCase final
{
public:
    static std::variant<AcousticCase, acoustic::InputFailure> Create(
        std::size_t index, double longitude, double latitude, double frequency, double sonarDepth, double targetDepth,
        int calType
    );
    std::size_t Index() const noexcept { return m_index; }
    double Longitude() const noexcept { return m_longitude; }  ///< 单位：度。
    double Latitude() const noexcept { return m_latitude; }    ///< 单位：度。
    double Frequency() const noexcept { return m_frequency; }  ///< 单位：Hz。
    double SonarDepth() const noexcept { return m_sonarDepth; }  ///< 原入口量，单位米，不必是单源实际深度。
    double TargetDepth() const noexcept { return m_targetDepth; }  ///< 单位：米。
    int CalType() const noexcept { return m_calType; }
    /** @brief ACT/MIX总是计算；其他编号只有FAST(0)计算。 */
    bool IsCalculated(int acType) const noexcept;
    /** @brief ACT/MIX按RX target、TX sonar；其他编号单角色实际使用target，不反转方位。 */
    std::vector<PlannedSource> Sources() const;
    /** @brief 只按原起点NaN或源深严格大于水深判无传播；0/equal不替换成70层填充。 */
    bool CanPropagate(double sourceDepth, const AcousticOrigin& origin) const noexcept;
    /** @brief 只在存在真实传播角色时校验TL模式；原显式阵列覆盖为Coherent。 */
    std::optional<acoustic::InputFailure> CheckPropagationMode(const AcousticTaskParameters& task) const;
    /** @brief 使用同一输入已规范化的传播/任务值形成准备配方，不运行宿主或文件读取。 */
    std::variant<CalculationPlan, acoustic::InputFailure> MakePlan(
        const AcousticPropagation& propagation, const AcousticTaskParameters& task
    ) const;

    /** @brief 建立有界角色槽；每槽只处于未准备、预期远端或完整角色三个业务状态之一。 */
    std::optional<acoustic::ResultFailure> InitializeResults(std::size_t directionCount);
    /** @brief 编码成功后固定叶合同；已准备或已接收的槽不允许覆盖。 */
    std::optional<acoustic::ResultFailure> ExpectResult(ExpectedSection expected);
    /** @brief 核对三元键与纯物理合同后接管远端场；重复及坏关联不修改已有槽。 */
    std::optional<acoustic::ResultFailure> AcceptResult(acoustic::SectionResult result);
    /** @brief 接管工况已经判定的local填充；禁止把有效求解设置或回执伪装成本地场。 */
    std::optional<acoustic::ResultFailure> AcceptLocal(std::size_t directionIndex, CollectedSource source);
    /** @brief 完整后移动角色场并执行原索引合成；未计算工况不建立角色槽。 */
    std::variant<acoustic::CaseResult, acoustic::ResultFailure> Assemble(const AcousticPropagation& propagation);
    /** @brief 本工况结果槽及拥有容器的真实capacity，单位字节，溢出返回size_t最大值。 */
    std::size_t MemorySize() const noexcept;
    /** @brief 已接管角色场的真实数组capacity，单位字节，用于与元数据分开计费。 */
    std::size_t FieldMemorySize() const noexcept;

private:
    struct UnpreparedSource
    {
    };
    using SourceSlot = std::variant<UnpreparedSource, ExpectedSection, CollectedSource>;
    std::optional<std::size_t> SlotIndex(const acoustic::SectionKey& key) const noexcept;
    AcousticCase(
        std::size_t index, double longitude, double latitude, double frequency, double sonarDepth, double targetDepth,
        int calType
    );
    std::size_t m_index;
    double m_longitude;    ///< 单位：度。
    double m_latitude;     ///< 单位：度。
    double m_frequency;    ///< 单位：Hz。
    double m_sonarDepth;   ///< 单位：米。
    double m_targetDepth;  ///< 单位：米。
    int m_calType;
    std::size_t m_directionCount = 0;
    std::vector<SourceSlot> m_slots;
};
}  // namespace dcp::acoustic_plugin

#endif  // DCP_ACOUSTIC_PLUGIN_ACOUSTIC_CASE_H

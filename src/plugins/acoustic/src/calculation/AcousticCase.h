#ifndef DCP_ACOUSTIC_PLUGIN_ACOUSTIC_CASE_H
#define DCP_ACOUSTIC_PLUGIN_ACOUSTIC_CASE_H

#include <cstddef>
#include <optional>
#include <variant>
#include <vector>

#include "CalculationPlan.h"

namespace dcp::acoustic_plugin {
struct AcousticPropagation;
struct AcousticTaskParameters;
/** @brief 原第一方向起点的读取值；分支判定发生在求解JSON六位量化之前。 */
struct AcousticOrigin
{
    double soundSpeed = 0.0;  ///< 单位：m/s，NaN保持原分支含义。
    double waterDepth = 0.0;  ///< 单位：米，原读取后的正水深。
};

/** @brief 原计划中的一个有序工况值，不保存宿主、RPC、读取会话或共享任务参数副本。 */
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

private:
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
};
}  // namespace dcp::acoustic_plugin

#endif  // DCP_ACOUSTIC_PLUGIN_ACOUSTIC_CASE_H

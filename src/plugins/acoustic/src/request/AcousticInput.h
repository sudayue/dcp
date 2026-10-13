#ifndef DCP_ACOUSTIC_PLUGIN_ACOUSTIC_INPUT_H
#define DCP_ACOUSTIC_PLUGIN_ACOUSTIC_INPUT_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "acoustic/AcousticTypes.h"
#include "calculation/AcousticCase.h"

namespace dcp::acoustic_plugin {
struct AcousticSourceFiles
{
    std::string bathymetryFilePath;
    std::string soundSpeedFilePath;
    std::string sedimentFilePath;  ///< 保留原入口量，实际三材料按资源家族选择。
};
struct AcousticPropagation
{
    int acType = 0;
    std::size_t calMonth = 1;
    std::vector<double> directions;  ///< 单位：度，保留原顺序和重复方位。
    double calRange = 0.0;           ///< 原入口单位：公里。
    double rangeResolution = 0.0;    ///< 原入口单位：公里。
    double depthResolution = 0.0;    ///< 单位：米。
};
/** @brief 整份原任务只规范化一次；每个工况按需借用，不复制观测数组。 */
struct AcousticTaskParameters
{
    std::uint32_t modelCode = 999;  ///< 只回显原身份，目标路径不据此调度算法。
    acoustic::SolverParameters solver;
    std::string runType = "Incoherent";  ///< 原必要字段身份，非TL分支不冒充Incoherent执行。
    int dataOriginType = -1;
    std::uint32_t arrayMode = 0;
    double arrayAngle = 0.0;  ///< 单位：度。
    std::optional<acoustic::SoundSpeedObservation> observation;
};
/** @brief 正式计划与原任务的拥有型规范化入口；没有程序名模式，不保存宿主状态。 */
class AcousticInput final
{
public:
    /** @brief 按原JsonPro顺序建立整组默认、数值字符串、角色与观测/阵列规则。
     * @note planJson为sourceFiles/propagation/cases对象，taskJson为原parameters JSON。
     *       task的无关字段保留原正文，不实施全对象未知字段拒绝；失败不交付部分对象。
     */
    static std::variant<AcousticInput, acoustic::InputFailure> Create(
        std::string_view planJson, std::string_view taskJson
    );
    /** @brief 正式根正文仅含plan/task；一次解析后交付整组拥有值，不退回flat请求。 */
    static std::variant<AcousticInput, acoustic::InputFailure> Create(std::string_view requestJson);
    const AcousticSourceFiles& SourceFiles() const noexcept { return m_sourceFiles; }
    const AcousticPropagation& Propagation() const noexcept { return m_propagation; }
    const AcousticTaskParameters& TaskParameters() const noexcept { return m_taskParameters; }
    const std::vector<AcousticCase>& Cases() const noexcept { return m_cases; }
    const std::string& TaskJson() const noexcept { return m_taskJson; }

private:
    AcousticInput(
        AcousticSourceFiles sourceFiles, AcousticPropagation propagation, AcousticTaskParameters taskParameters,
        std::vector<AcousticCase> cases, std::string taskJson
    );
    AcousticSourceFiles m_sourceFiles;
    AcousticPropagation m_propagation;
    AcousticTaskParameters m_taskParameters;
    std::vector<AcousticCase> m_cases;
    std::string m_taskJson;
};
}  // namespace dcp::acoustic_plugin

#endif  // DCP_ACOUSTIC_PLUGIN_ACOUSTIC_INPUT_H

#ifndef DCP_ACOUSTIC_ACOUSTIC_ENVIRONMENT_PREPARER_H
#define DCP_ACOUSTIC_ACOUSTIC_ENVIRONMENT_PREPARER_H

#include <optional>
#include <variant>
#include <vector>

#include "PreparationTypes.h"
#include "acoustic/CalculationPlan.h"
#include "acoustic/Contract/EnvironmentOptions.h"
#include "environment/EnvironmentReader.h"

namespace dcp::acoustic {
/** @brief 声学准备对象；只读取和装配物理环境，不启动 Job 或求解。 */
class AcousticEnvironmentPreparer
{
public:
    /** @brief 校验两份固定布局数据规格及显式材料，不读取文件。
     * @note 借用 reader、environment、plan，三者必须保持地址稳定且覆盖对象生命周期；选项与计划只读。
     */
    static std::variant<AcousticEnvironmentPreparer, PreparationFailure> Create(
        environment::EnvironmentReader& reader, const EnvironmentOptions& environment, const CalculationPlan& plan
    );
    /** @brief 按声速覆盖深度估计单角色物理结果字节数；不含 HTTP 和解码额外份数。 */
    std::variant<std::size_t, PreparationFailure> EstimateResultBytes();
    /** @brief 读取冻结规格元数据与有界采样索引，估计准备后环境数组；在大场数组分配前调用。
     * 点数取决于初始位置、传播箱体与数据轴，不取决于方位；实际准备仍核对覆盖和容量。
     */
    std::variant<std::size_t, PreparationFailure> EstimateEnvironmentBytes();
    /** @brief 准备一个方位的自有物理断面；检查全部角色及阵元后返回，不生成任务身份。 */
    std::variant<PreparedSection, PreparationFailure> Prepare(double bearingDeg);

private:
    AcousticEnvironmentPreparer(
        environment::EnvironmentReader& reader, const EnvironmentOptions& environment, const CalculationPlan& plan,
        environment::DatasetSpec soundSpec, environment::DatasetSpec bathymetrySpec
    );
    struct Sources;
    std::variant<Sources, PreparationFailure> ReadSources(
        const environment::GeographicSection& section, const environment::DatasetSpec& soundSpec,
        const environment::DatasetSpec& bathymetrySpec
    );
    static std::optional<PreparationFailure> CorrectSources(
        Sources& sources, const EnvironmentOptions& options, bool applyObservation
    );
    static std::variant<PreparedSection, PreparationFailure> Configure(
        const Sources& sources, const environment::GeographicSection& section, double rangeStepM, double depthStepM,
        SolverParameters solver, const std::vector<PlannedSource>& sourcesToSolve
    );
    static std::variant<PreparedSection, PreparationFailure> Assemble(
        Sources sources, const EnvironmentOptions& options, PreparedSection result
    );
    environment::EnvironmentReader& m_reader;
    const EnvironmentOptions& m_environment;
    const CalculationPlan& m_plan;
    environment::DatasetSpec m_soundSpec;
    environment::DatasetSpec m_bathymetrySpec;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_ACOUSTIC_ENVIRONMENT_PREPARER_H

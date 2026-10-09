#ifndef DCP_ACOUSTIC_ACOUSTIC_ENVIRONMENT_PREPARER_H
#define DCP_ACOUSTIC_ACOUSTIC_ENVIRONMENT_PREPARER_H

#include <cstddef>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "PreparationTypes.h"
#include "acoustic/CalculationPlan.h"
#include "acoustic/Contract/EnvironmentOptions.h"
#include "environment/EnvironmentReader.h"

namespace dcp::acoustic {
/** @brief 一次计算的冻结环境与声学准备；只读取和装配物理环境，不启动 Job 或求解。 */
class AcousticEnvironmentPreparer
{
public:
    /** @brief 校验显式材料，读取两份固定布局数据的元数据，冻结文件身份并完成容量估算。
     * @return 可用于全部方位的准备对象；规格、文件读取、覆盖或容量失败时不返回部分对象。
     * @note 借用 reader、environment、plan，三者必须保持地址稳定且覆盖对象生命周期；选项与计划只读。
     *       成功后仅保留规格、属性指纹及容量估计，不保留元数据坐标轴副本。
     */
    static std::variant<AcousticEnvironmentPreparer, PreparationFailure> Create(
        environment::EnvironmentReader& reader, const EnvironmentOptions& options, const CalculationPlan& plan
    );
    /** @brief 冻结元数据对应的单角色物理结果字节估计；不含 HTTP 和解码额外份数，不读取文件。 */
    std::size_t EstimateResultBytes() const noexcept { return m_resultBytes; }
    /** @brief 冻结元数据对应的准备后环境数组字节估计，不读取文件。
     * 点数取决于初始位置、传播箱体与数据轴，不取决于方位；实际准备仍复核身份、覆盖和容量。
     */
    std::size_t EstimateEnvironmentBytes() const noexcept { return m_environmentBytes; }
    /** @brief 复核两份文件与创建时的属性指纹；跨异步结果消费或最终交付边界调用，不声称是内容 SHA-256。 */
    std::optional<PreparationFailure> VerifyData() const;
    /** @brief 准备一个方位的自有物理断面；读取前后复核冻结身份，检查全部角色及阵元，不生成任务身份。 */
    std::variant<PreparedSection, PreparationFailure> Prepare(double bearingDeg);

private:
    AcousticEnvironmentPreparer(
        environment::EnvironmentReader& reader, const EnvironmentOptions& environment, const CalculationPlan& plan,
        environment::DatasetSpec soundSpec, environment::DatasetSpec bathymetrySpec
    );
    std::variant<std::size_t, PreparationFailure> EstimateResultBytes(const environment::DatasetInfo& info) const;
    std::variant<std::size_t, PreparationFailure> EstimateEnvironmentBytes(
        const environment::DatasetInfo& soundInfo, const environment::DatasetInfo& bathymetryInfo
    ) const;
    struct Sources;
    std::variant<Sources, PreparationFailure> ReadSources(const environment::GeographicSection& section);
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
    std::string m_soundFingerprint;
    std::string m_bathymetryFingerprint;
    std::size_t m_resultBytes = 0;
    std::size_t m_environmentBytes = 0;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_ACOUSTIC_ENVIRONMENT_PREPARER_H

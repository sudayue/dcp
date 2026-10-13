#ifndef DCP_ACOUSTIC_PLUGIN_ACOUSTIC_ENVIRONMENT_PREPARER_H
#define DCP_ACOUSTIC_PLUGIN_ACOUSTIC_ENVIRONMENT_PREPARER_H

#include <cstddef>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "AcousticCase.h"
#include "CalculationPlan.h"
#include "EnvironmentOptions.h"
#include "acoustic/AcousticTypes.h"
#include "environment/Environment.h"

namespace dcp::acoustic_plugin {
/** @brief 一次计算的冻结环境与声学准备；管理文件身份、角色计划及读取，委托模块准备纯物理断面，不启动 Job 或求解。 */
class AcousticEnvironmentPreparer
{
public:
    struct CaseSection
    {
        environment::EnvironmentSection environment;
        acoustic::PreparationRecord preparation;
    };
    /** @brief 冻结工况来源与容量；原格式先预检全部方位，generic CF 保留原逐方向覆盖规则。
     * @param maxPlanningSize 原格式冻结元数据、文件与小型采样计划的容量上限，单位字节。
     * @return 可用于全部方位的准备对象；失败时不交付部分选择，不读取全部方位的大矩阵。
     * @note 借用 environment、plan，generic 路径还借用 reader，借用必须覆盖对象生命周期。
     *       原格式会话独立拥有读取资源，缓存命中的元数据也计入 PlanningSize。
     */
    static std::variant<AcousticEnvironmentPreparer, acoustic::PreparationFailure> Create(
        environment::EnvironmentReader& reader, const EnvironmentOptions& options, const CalculationPlan& plan,
        std::size_t maxPlanningSize = 16 * 1024 * 1024
    );
    /** @brief 冻结元数据对应的单角色物理结果字节估计；不含 HTTP 和解码额外份数，不读取文件。 */
    std::size_t EstimateResultSize() const noexcept { return m_resultSize; }
    /** @brief 冻结元数据对应的准备后环境数组字节估计，不读取文件。
     * 点数取决于初始位置、传播箱体与数据轴，不取决于方位；实际准备仍复核身份、覆盖和容量。
     */
    std::size_t EstimateEnvironmentSize() const noexcept { return m_environmentSize; }
    /** @brief 原格式仍保活的冻结资源容量，单位字节，不随方位或缓存命中而归零。 */
    std::size_t PlanningSize() const noexcept;
    /** @brief 真实数组来源的拥有记录，不含淘汰的选择资源。 */
    std::vector<environment::SourceRecord> DataSources() const;
    /** @brief 复核实际数据及选择期间冻结的资源；跨异步消费/最终交付调用，不声称是内容 SHA-256。 */
    std::optional<acoustic::PreparationFailure> VerifyData() const;
    /** @brief 准备一个方位的自有物理断面；读取前后复核冻结身份，检查全部角色及阵元，不生成任务身份。 */
    std::variant<acoustic::PreparedSection, acoustic::PreparationFailure> Prepare(std::size_t sectionIndex);
    /** @brief 原工况首方向起点；首次读取0号槽并保留至ReadCaseSection(0)，不重复读大矩阵。 */
    std::variant<AcousticOrigin, acoustic::PreparationFailure> InspectOrigin();
    /** @brief 接管一个原格式槽及真实来源；重复方向仍用各自索引，两角色可共享一次读取值。 */
    std::variant<CaseSection, acoustic::PreparationFailure> ReadCaseSection(std::size_t sectionIndex);
    /** @brief 每方向一次准备环境与真实传播角色；只有native在此一处NaN默认，角色最后由PrepareSource安装。 */
    std::variant<acoustic::PreparedSection, acoustic::PreparationFailure> PrepareCaseSection(
        CaseSection section, std::vector<double> sourceDepths
    ) const;

private:
    static std::variant<AcousticEnvironmentPreparer, acoustic::PreparationFailure> CreateNative(
        environment::EnvironmentReader& reader, const EnvironmentOptions& options, const CalculationPlan& plan,
        const NativeResourceOptions& resources, std::size_t maxPlanningSize
    );
    static std::variant<AcousticEnvironmentPreparer, acoustic::PreparationFailure> CreateGeneric(
        environment::EnvironmentReader& reader, const EnvironmentOptions& options, const CalculationPlan& plan
    );
    struct GenericSources
    {
        environment::EnvironmentReader* reader;  ///< 只借用，不管理 Reader 生命周期。
        environment::DatasetSpec soundSpec;
        environment::DatasetSpec bathymetrySpec;
        std::string soundFingerprint;
        std::string bathymetryFingerprint;
    };
    AcousticEnvironmentPreparer(
        const EnvironmentOptions& environment, const CalculationPlan& plan,
        std::variant<GenericSources, environment::SectionEnvironmentSession> sources
    );
    std::variant<std::size_t, acoustic::PreparationFailure> EstimateResultSize(double maximumDepth) const;
    std::variant<std::size_t, acoustic::PreparationFailure> EstimateEnvironmentSize(
        const environment::DatasetInfo& soundInfo, const environment::DatasetInfo& bathymetryInfo
    ) const;
    std::variant<std::size_t, acoustic::PreparationFailure> EstimateEnvironmentSize(
        const environment::SectionEnvironmentPlan& plan
    ) const;
    struct Sources;
    std::variant<Sources, acoustic::PreparationFailure> ReadSources(const environment::GeographicSection& section);
    std::variant<acoustic::PreparedSection, acoustic::PreparationFailure> PrepareNative(std::size_t sectionIndex);
    acoustic::SectionPreparationParameters Parameters() const;
    acoustic::PreparationRecord Preparation(std::vector<environment::SourceRecord> sources) const;
    std::optional<acoustic::PreparationFailure> ApplyCaseObservation(CaseSection& section) const;
    const EnvironmentOptions& m_environment;
    const CalculationPlan& m_plan;
    std::variant<GenericSources, environment::SectionEnvironmentSession> m_sources;
    std::optional<CaseSection> m_originSection;
    std::size_t m_resultSize = 0;       ///< 单位：字节。
    std::size_t m_environmentSize = 0;  ///< 单位：字节。
};
}  // namespace dcp::acoustic_plugin

#endif  // DCP_ACOUSTIC_PLUGIN_ACOUSTIC_ENVIRONMENT_PREPARER_H

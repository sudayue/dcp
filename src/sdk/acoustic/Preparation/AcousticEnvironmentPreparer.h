#ifndef DCP_ACOUSTIC_ENVIRONMENT_PREPARER_H
#define DCP_ACOUSTIC_ENVIRONMENT_PREPARER_H

#include <optional>
#include <variant>
#include <vector>

#include "PreparationTypes.h"
#include "TaskPlanner.h"
#include "dcp/acoustic/TlRequest.h"
#include "environment/EnvironmentReader.h"

namespace dcp::acoustic {
/** @brief 声学准备入口；读取和数值装配，不启动 RPC、Job 或算法。 */
class AcousticEnvironmentPreparer
{
public:
    /** @brief reader 为借用；必须覆盖所有 Prepare 调用的生命周期。 */
    explicit AcousticEnvironmentPreparer(environment::EnvironmentReader& reader);
    /** @brief 为指定方位准备一份自有环境；一次检查计划中所有角色深度并按计划应用观测。
     * @param request 本次公开计算请求；仅在调用内借用。
     * @param sectionIndex 方位下标，越界返回输入失败。
     * @param plan 由同一 request 成功生成的角色计划；仅在调用内借用。
     * @return 可供本方位各角色依次编码的输入与准备记录，或明确失败。
     */
    std::variant<PreparedSection, PreparationFailure> Prepare(
        const TlRequest& request, std::size_t sectionIndex, const TaskPlan& plan
    );

private:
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
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_ENVIRONMENT_PREPARER_H

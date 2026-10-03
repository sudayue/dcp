#ifndef DCP_ACOUSTIC_ENVIRONMENT_PREPARER_H
#define DCP_ACOUSTIC_ENVIRONMENT_PREPARER_H

#include <optional>
#include <variant>
#include <vector>

#include "PreparationTypes.h"
#include "dcp/acoustic/EnvironmentOptions.h"
#include "environment/EnvironmentReader.h"

namespace dcp::acoustic {
/** @brief 声学准备入口；读取和数值装配，不启动 RPC、Job 或算法。 */
class AcousticEnvironmentPreparer
{
public:
    /** @brief reader 为借用；必须覆盖所有 Prepare 调用的生命周期。 */
    explicit AcousticEnvironmentPreparer(environment::EnvironmentReader& reader);
    /** @brief 为一个方位采样环境，构造实际接收网格和原传播箱体。
     * @param sourceDepthsM 本断面所有角色的声源深度；任一无效时在派发前失败。
     * @param applyObservation 是否应用已借用的观测；SDK 单源分支传 false，不复制或校验被忽略观测。
     * @return 自有准备结果或明确失败；范围、步长和深度均为米。
     */
    std::variant<PreparedEnvironment, PreparationFailure> Prepare(
        const environment::GeographicSection& section, const EnvironmentOptions& options, double rangeStepM,
        double depthStepM, SolverParameters solver, const std::vector<double>& sourceDepthsM,
        bool applyObservation = true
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
    static std::variant<PreparedEnvironment, PreparationFailure> Configure(
        const Sources& sources, const environment::GeographicSection& section, double rangeStepM, double depthStepM,
        SolverParameters solver, const std::vector<double>& sourceDepthsM
    );
    static std::variant<PreparedEnvironment, PreparationFailure> Assemble(
        Sources sources, const EnvironmentOptions& options, PreparedEnvironment result
    );
    environment::EnvironmentReader& m_reader;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_ENVIRONMENT_PREPARER_H

#include "AcousticCase.h"

#include <cmath>
#include <utility>

#include "request/AcousticInput.h"

namespace dcp::acoustic_plugin {
AcousticCase::AcousticCase(
    std::size_t index, double longitude, double latitude, double frequency, double sonarDepth, double targetDepth,
    int calType
)
    : m_index(index)
    , m_longitude(longitude)
    , m_latitude(latitude)
    , m_frequency(frequency)
    , m_sonarDepth(sonarDepth)
    , m_targetDepth(targetDepth)
    , m_calType(calType)
{
}
std::variant<AcousticCase, acoustic::InputFailure> AcousticCase::Create(
    std::size_t index, double longitude, double latitude, double frequency, double sonarDepth, double targetDepth,
    int calType
)
{
    if (!std::isfinite(longitude) || !std::isfinite(latitude) || !std::isfinite(frequency) ||
        !std::isfinite(sonarDepth) || !std::isfinite(targetDepth)) {
        return acoustic::InputFailure{"工况包含非有限数值，原读取/求解无法安全执行"};
    }
    // 保留原入口明确拒绝；不把原Runner的calType 2..4或当前任意物理上限加到此处。
    if (latitude < -90.0 || latitude > 90.0 || longitude > 360.0 || sonarDepth < 2.0 || frequency <= 1e-3) {
        return acoustic::InputFailure{"工况不满足原入口的经纬度、声纳深度或频率条件"};
    }
    return AcousticCase(index, longitude, latitude, frequency, sonarDepth, targetDepth, calType);
}
bool AcousticCase::IsCalculated(int acType) const noexcept
{
    return m_calType == 4 || m_calType == 5 || acType == 0;
}
std::vector<PlannedSource> AcousticCase::Sources() const
{
    if (m_calType == 4 || m_calType == 5) {
        return {{acoustic::SourceRole::kReceive, m_targetDepth}, {acoustic::SourceRole::kTransmit, m_sonarDepth}};
    }
    return {{acoustic::SourceRole::kSingle, m_targetDepth}};
}
bool AcousticCase::CanPropagate(double sourceDepth, const AcousticOrigin& origin) const noexcept
{
    return !(std::isnan(origin.soundSpeed) || sourceDepth > origin.waterDepth);
}
std::optional<acoustic::InputFailure> AcousticCase::CheckPropagationMode(const AcousticTaskParameters& task) const
{
    if (task.arrayMode == 1 || task.arrayMode == 2) {
        return std::nullopt;
    }
    if (task.runType == "Incoherent" || task.runType == "Coherent" || task.runType == "SemiCoherent") {
        return std::nullopt;
    }
    return acoustic::InputFailure{"原RunType不产生本声场TL合同：" + task.runType};
}
std::variant<CalculationPlan, acoustic::InputFailure> AcousticCase::MakePlan(
    const AcousticPropagation& propagation, const AcousticTaskParameters& task
) const
{
    CalculationParameters parameters;
    parameters.longitude = m_longitude;
    parameters.latitude = m_latitude;
    parameters.frequency = m_frequency;
    parameters.bearings = propagation.directions;
    parameters.maxRange = propagation.calRange * 1000.0;
    parameters.rangeStep = propagation.rangeResolution * 1000.0;
    parameters.depthStep = propagation.depthResolution;
    parameters.solver = task.solver;
    if (task.arrayMode == 1 || task.arrayMode == 2) {
        auto& array = parameters.solver.verticalArray;
        array.enabled = true;
        array.elementCount = 5;
        if (task.arrayMode == 2) {
            array.elementCount = 18;
        }
        array.elementSpacing = 2.54;
        array.steeringAngle = task.arrayAngle;
        array.normalizePower = true;
        array.phaseSign = -1;
        parameters.solver.fieldMode = acoustic::FieldMode::kCoherent;
    }
    parameters.sources = SingleSource{m_targetDepth};
    if (m_calType == 4) {
        parameters.sources = ActSources{m_sonarDepth, m_targetDepth};
    } else if (m_calType == 5) {
        parameters.sources = MixSources{m_sonarDepth, m_targetDepth};
    }
    CalculationPlan plan(std::move(parameters));
    plan.m_sources = Sources();
    return plan;
}
}  // namespace dcp::acoustic_plugin

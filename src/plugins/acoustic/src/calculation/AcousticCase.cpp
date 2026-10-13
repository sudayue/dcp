#include "AcousticCase.h"

#include <cmath>
#include <limits>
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
        array.actual.steeringAngle = task.arrayAngle;
        array.actual.normalizePower = true;
        array.actual.phaseSign = -1;
        parameters.solver.settings.fieldMode = acoustic::FieldMode::kCoherent;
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
std::optional<std::size_t> AcousticCase::SlotIndex(const acoustic::SectionKey& key) const noexcept
{
    if (!key.caseIndex || !key.directionIndex || *key.caseIndex != m_index || *key.directionIndex >= m_directionCount) {
        return std::nullopt;
    }
    std::size_t role = 0;
    std::size_t roleCount = 1;
    if (m_calType == 4 || m_calType == 5) {
        roleCount = 2;
        if (key.role == acoustic::SourceRole::kReceive) {
            role = 0;
        } else if (key.role == acoustic::SourceRole::kTransmit) {
            role = 1;
        } else {
            return std::nullopt;
        }
    } else if (key.role != acoustic::SourceRole::kSingle) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(*key.directionIndex) * roleCount + role;
}
std::optional<acoustic::ResultFailure> AcousticCase::InitializeResults(std::size_t directionCount)
{
    const auto roleCount = m_calType == 4 || m_calType == 5 ? 2U : 1U;
    if (m_directionCount != 0 || directionCount == 0 ||
        directionCount > std::numeric_limits<std::size_t>::max() / roleCount) {
        return acoustic::ResultFailure{"工况角色槽重复建立、为空或数量溢出"};
    }
    m_directionCount = directionCount;
    m_slots.resize(directionCount * roleCount);
    return std::nullopt;
}
std::optional<acoustic::ResultFailure> AcousticCase::ExpectResult(ExpectedSection expected)
{
    const auto index = SlotIndex(expected.key);
    if (!index || !std::holds_alternative<UnpreparedSource>(m_slots[*index])) {
        return acoustic::ResultFailure{"预期叶合同关联未知或角色已经准备"};
    }
    m_slots[*index] = std::move(expected);
    return std::nullopt;
}
std::optional<acoustic::ResultFailure> AcousticCase::AcceptResult(acoustic::SectionResult result)
{
    const auto index = SlotIndex(result.key);
    if (!index) {
        return acoustic::ResultFailure{"远端角色结果关联未知工况或方向"};
    }
    const auto* expected = std::get_if<ExpectedSection>(&m_slots[*index]);
    if (!expected) {
        return acoustic::ResultFailure{"远端角色结果重复或尚未完成准备"};
    }
    auto accepted = AcceptSectionResult(std::move(result), *expected);
    if (const auto* failure = std::get_if<acoustic::ResultFailure>(&accepted)) {
        return *failure;
    }
    m_slots[*index] = std::get<CollectedSource>(std::move(accepted));
    return std::nullopt;
}
std::optional<acoustic::ResultFailure> AcousticCase::AcceptLocal(std::size_t directionIndex, CollectedSource source)
{
    const auto index = SlotIndex({m_index, directionIndex, source.summary.role});
    if (!index || !std::holds_alternative<UnpreparedSource>(m_slots[*index]) || source.summary.effectiveSolver) {
        return acoustic::ResultFailure{"本地填充角色关联未知、重复或混入真实求解设置"};
    }
    m_slots[*index] = std::move(source);
    return std::nullopt;
}
std::variant<acoustic::CaseResult, acoustic::ResultFailure> AcousticCase::Assemble(
    const AcousticPropagation& propagation
)
{
    if (!IsCalculated(propagation.acType)) {
        return AssembleResults(*this, propagation, {});
    }
    for (const auto& slot : m_slots) {
        if (!std::holds_alternative<CollectedSource>(slot)) {
            return acoustic::ResultFailure{"工况缺少完整的必需角色声场"};
        }
    }
    std::vector<CollectedSource> results;
    results.reserve(m_slots.size());
    for (auto& slot : m_slots) {
        results.push_back(std::get<CollectedSource>(std::move(slot)));
    }
    m_slots.clear();
    return AssembleResults(*this, propagation, std::move(results));
}
std::size_t AcousticCase::MemorySize() const noexcept
{
    const auto maximum = std::numeric_limits<std::size_t>::max();
    if (m_slots.capacity() > maximum / sizeof(SourceSlot)) {
        return maximum;
    }
    auto bytes = m_slots.capacity() * sizeof(SourceSlot);
    const auto add = [&bytes](std::size_t extra) {
        if (extra > maximum - bytes) {
            bytes = maximum;
        } else {
            bytes += extra;
        }
    };
    for (const auto& slot : m_slots) {
        if (const auto* expected = std::get_if<ExpectedSection>(&slot)) {
            add(SourceMemorySize(expected->physical.source));
            add(PreparationMemorySize(expected->physical.preparation));
        } else if (const auto* collected = std::get_if<CollectedSource>(&slot)) {
            add(CollectedMemorySize(*collected));
        }
    }
    return bytes;
}
std::size_t AcousticCase::FieldMemorySize() const noexcept
{
    auto bytes = std::size_t{0};
    for (const auto& slot : m_slots) {
        if (const auto* collected = std::get_if<CollectedSource>(&slot)) {
            const auto extra = acoustic_plugin::FieldMemorySize(collected->field);
            if (extra > std::numeric_limits<std::size_t>::max() - bytes) {
                return std::numeric_limits<std::size_t>::max();
            }
            bytes += extra;
        }
    }
    return bytes;
}
}  // namespace dcp::acoustic_plugin

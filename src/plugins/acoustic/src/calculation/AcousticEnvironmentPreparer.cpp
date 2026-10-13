
#include "AcousticEnvironmentPreparer.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

#include "acoustic/Acoustic.h"

namespace dcp::acoustic_plugin {
using acoustic::BottomMaterial;
using acoustic::DataSourceRecord;
using acoustic::InputContract;
using acoustic::kMaxAcousticCells;
using acoustic::PreparationCode;
using acoustic::PreparationFailure;
using acoustic::PreparedSection;
using acoustic::ReceiverGrid;

namespace {

PreparationFailure ReadFailure(const environment::EnvironmentReadFailure& failure)
{
    if (failure.code == environment::EnvironmentReadCode::kCapacity) {
        return {PreparationCode::kCapacity, failure.message};
    }
    if (failure.code == environment::EnvironmentReadCode::kInvalidInput) {
        return {PreparationCode::kInvalidInput, failure.message};
    }
    return {PreparationCode::kDataError, failure.message};
}

}  // namespace

struct AcousticEnvironmentPreparer::Sources
{
    environment::SoundSpeedSection sound;
    environment::ElevationSection elevation;
    environment::SourceRecord soundProvenance;
    environment::SourceRecord bathymetryProvenance;
};

AcousticEnvironmentPreparer::AcousticEnvironmentPreparer(
    const EnvironmentOptions& environment, const CalculationPlan& plan,
    std::variant<GenericSources, environment::SectionEnvironmentSession> sources
)
    : m_environment(environment)
    , m_plan(plan)
    , m_sources(std::move(sources))
{
}
std::variant<AcousticEnvironmentPreparer, PreparationFailure> AcousticEnvironmentPreparer::Create(
    environment::EnvironmentReader& reader, const EnvironmentOptions& options, const CalculationPlan& plan,
    std::size_t maxPlanningSize
)
{
    if (options.nativeResources) {
        return CreateNative(reader, options, plan, options.nativeResources.value(), maxPlanningSize);
    }
    return CreateGeneric(reader, options, plan);
}
std::variant<AcousticEnvironmentPreparer, PreparationFailure> AcousticEnvironmentPreparer::CreateNative(
    environment::EnvironmentReader& reader, const EnvironmentOptions& options, const CalculationPlan& plan,
    const NativeResourceOptions& resources, std::size_t maxPlanningSize
)
{
    const auto& request = plan.Parameters();
    environment::SectionEnvironmentRequest sourceRequest;
    sourceRequest.soundSpeed = options.soundSpeed;
    sourceRequest.bathymetry = options.bathymetry;
    sourceRequest.soundSpeedLayout = resources.soundSpeedLayout;
    sourceRequest.resourceRoot = resources.resourceRoot;
    sourceRequest.calendarMonth = resources.calendarMonth;
    sourceRequest.longitude = request.longitude;
    sourceRequest.latitude = request.latitude;
    sourceRequest.queryRange = request.solver.settings.boxRange;
    if (sourceRequest.queryRange == 0.0) {
        sourceRequest.queryRange = request.maxRange + 1000.0;
    }
    if (!std::isfinite(sourceRequest.queryRange) || sourceRequest.queryRange <= request.maxRange ||
        sourceRequest.queryRange > 10000000.0) {
        return PreparationFailure{PreparationCode::kInvalidInput, "传播箱体范围必须大于接收范围"};
    }
    sourceRequest.frequency = request.frequency;
    sourceRequest.bearings = request.bearings;
    auto opened = reader.OpenSections(sourceRequest, maxPlanningSize);
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&opened)) {
        return ReadFailure(*failure);
    }
    AcousticEnvironmentPreparer preparer(
        options, plan, std::get<environment::SectionEnvironmentSession>(std::move(opened))
    );
    const auto& session = std::get<environment::SectionEnvironmentSession>(preparer.m_sources);
    for (std::size_t index = 0; index < session.SectionCount(); ++index) {
        const auto* section = session.Plan(index);
        if (!section) {
            return PreparationFailure{PreparationCode::kDataError, "原格式工况采样计划缺少方位槽"};
        }
        auto resultSize = preparer.EstimateResultSize(section->maximumSoundDepth);
        auto environmentSize = preparer.EstimateEnvironmentSize(*section);
        if (const auto* failure = std::get_if<PreparationFailure>(&resultSize)) {
            return *failure;
        }
        if (const auto* failure = std::get_if<PreparationFailure>(&environmentSize)) {
            return *failure;
        }
        preparer.m_resultSize = std::max(preparer.m_resultSize, std::get<std::size_t>(resultSize));
        preparer.m_environmentSize = std::max(preparer.m_environmentSize, std::get<std::size_t>(environmentSize));
    }
    if (session.SectionCount() != request.bearings.size() || session.SectionCount() == 0) {
        return PreparationFailure{PreparationCode::kDataError, "原格式工况采样计划与方位数不一致"};
    }
    if (const auto failure = preparer.VerifyData()) {
        return *failure;
    }
    return preparer;
}
std::variant<AcousticEnvironmentPreparer, PreparationFailure> AcousticEnvironmentPreparer::CreateGeneric(
    environment::EnvironmentReader& reader, const EnvironmentOptions& options, const CalculationPlan& plan
)
{
    if (options.bottomMaterials.empty() || options.bottomMaterials.size() > 65536 ||
        options.bottomRange.size() > 65536 ||
        !std::all_of(options.bottomMaterials.begin(), options.bottomMaterials.end(), InputContract::IsValidMaterial)) {
        return PreparationFailure{PreparationCode::kInvalidInput, "显式底质配置无效"};
    }
    auto soundSpec = environment::MakeDatasetSpec(environment::DatasetLayout::kDirectSoundSpeed, options.soundSpeed);
    auto bottomSpec = environment::MakeDatasetSpec(environment::DatasetLayout::kGebco, options.bathymetry);
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&soundSpec)) {
        return ReadFailure(*failure);
    }
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&bottomSpec)) {
        return ReadFailure(*failure);
    }
    AcousticEnvironmentPreparer preparer(
        options, plan,
        GenericSources{
            &reader,
            std::get<environment::DatasetSpec>(std::move(soundSpec)),
            std::get<environment::DatasetSpec>(std::move(bottomSpec)),
            {},
            {}
        }
    );
    auto& sources = std::get<GenericSources>(preparer.m_sources);
    auto sound = reader.Inspect(sources.soundSpec);
    auto bathymetry = reader.Inspect(sources.bathymetrySpec);
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&sound)) {
        return PreparationFailure{PreparationCode::kDataError, failure->message};
    }
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&bathymetry)) {
        return PreparationFailure{PreparationCode::kDataError, failure->message};
    }
    const auto& soundInfo = std::get<environment::DatasetInfo>(sound);
    const auto& bathymetryInfo = std::get<environment::DatasetInfo>(bathymetry);
    sources.soundFingerprint = soundInfo.fingerprint;
    sources.bathymetryFingerprint = bathymetryInfo.fingerprint;
    if (soundInfo.depth.empty()) {
        return PreparationFailure{PreparationCode::kDataError, "所选声速数据没有深度轴"};
    }
    auto resultBytes = preparer.EstimateResultSize(soundInfo.depth.back());
    if (const auto* failure = std::get_if<PreparationFailure>(&resultBytes)) {
        return *failure;
    }
    auto environmentBytes = preparer.EstimateEnvironmentSize(soundInfo, bathymetryInfo);
    if (const auto* failure = std::get_if<PreparationFailure>(&environmentBytes)) {
        return *failure;
    }
    preparer.m_resultSize = std::get<std::size_t>(resultBytes);
    preparer.m_environmentSize = std::get<std::size_t>(environmentBytes);
    // 两份文件分别检查后仍可能变化，成功交付前复核共同冻结的身份。
    if (const auto failure = preparer.VerifyData()) {
        return *failure;
    }
    return preparer;
}
std::optional<PreparationFailure> AcousticEnvironmentPreparer::VerifyData() const
{
    if (const auto* session = std::get_if<environment::SectionEnvironmentSession>(&m_sources)) {
        if (const auto failure = session->VerifySources()) {
            return ReadFailure(*failure);
        }
        return std::nullopt;
    }
    const auto& sources = std::get<GenericSources>(m_sources);
    const auto verify = [&sources](
                            const environment::DatasetSpec& spec, const std::string& fingerprint
                        ) -> std::optional<PreparationFailure> {
        auto inspected = sources.reader->Inspect(spec);
        if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&inspected)) {
            return PreparationFailure{PreparationCode::kDataError, failure->message};
        }
        if (std::get<environment::DatasetInfo>(inspected).fingerprint != fingerprint) {
            return PreparationFailure{PreparationCode::kDataError, "计算期间数据文件身份变化，整次声学计算失败"};
        }
        return std::nullopt;
    };
    if (const auto failure = verify(sources.soundSpec, sources.soundFingerprint)) {
        return failure;
    }
    return verify(sources.bathymetrySpec, sources.bathymetryFingerprint);
}
std::size_t AcousticEnvironmentPreparer::PlanningSize() const noexcept
{
    if (const auto* session = std::get_if<environment::SectionEnvironmentSession>(&m_sources)) {
        return session->PlanningSize();
    }
    return 0;
}
std::vector<environment::SourceRecord> AcousticEnvironmentPreparer::DataSources() const
{
    if (const auto* session = std::get_if<environment::SectionEnvironmentSession>(&m_sources)) {
        return session->Sources();
    }
    const auto& sources = std::get<GenericSources>(m_sources);
    return {
        {sources.soundSpec.selection.datasetId, sources.soundSpec.quantity, sources.soundFingerprint,
         sources.soundSpec.selection.timeIndex, sources.soundSpec.selection.path},
        {sources.bathymetrySpec.selection.datasetId, sources.bathymetrySpec.quantity, sources.bathymetryFingerprint,
         sources.bathymetrySpec.selection.timeIndex, sources.bathymetrySpec.selection.path}
    };
}
std::variant<std::size_t, PreparationFailure> AcousticEnvironmentPreparer::EstimateResultSize(double maximumDepthM
) const
{
    const auto& request = m_plan.Parameters();
    const auto ranges = std::floor(request.maxRange / request.rangeStep) + 1.0;
    const auto depths = std::floor(maximumDepthM / request.depthStep) + 1.0;
    if (!std::isfinite(maximumDepthM) || maximumDepthM <= 0.0 || maximumDepthM > 100000.0 || !std::isfinite(ranges) ||
        !std::isfinite(depths) || ranges > 65536.0 || depths > 65536.0) {
        return PreparationFailure{PreparationCode::kCapacity, "按所选声速覆盖深度预留的结果网格超过预算"};
    }
    const ReceiverGrid grid{0.0, request.maxRange, static_cast<std::size_t>(ranges),
                            0.0, maximumDepthM,    static_cast<std::size_t>(depths)};
    const auto bytes = InputContract::ResultBytes(grid);
    if (!bytes) {
        return PreparationFailure{PreparationCode::kCapacity, "按所选声速覆盖深度预留的结果网格超过预算"};
    }
    return *bytes;
}
std::variant<std::size_t, PreparationFailure> AcousticEnvironmentPreparer::EstimateEnvironmentSize(
    const environment::DatasetInfo& soundInfo, const environment::DatasetInfo& bathymetryInfo
) const
{
    const auto& request = m_plan.Parameters();
    const auto boxRangeM =
        request.solver.settings.boxRange == 0.0 ? request.maxRange + 1000.0 : request.solver.settings.boxRange;
    const environment::GeographicSection section{
        request.longitude, request.latitude, request.bearings.front(), boxRangeM
    };
    auto soundSamples = environment::SampleSection(soundInfo, section, environment::SamplingRule::kGlobalFast);
    auto bottomSamples = environment::SampleSection(bathymetryInfo, section, environment::SamplingRule::kGlobalFast);
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&soundSamples)) {
        return ReadFailure(*failure);
    }
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&bottomSamples)) {
        return ReadFailure(*failure);
    }
    const auto columns = std::get<environment::GeographicSamples>(soundSamples).range.size() + 1;
    const auto depths = soundInfo.depth.size();
    const auto bottomPoints = std::get<environment::GeographicSamples>(bottomSamples).range.size();
    if (depths == 0 || columns > kMaxAcousticCells / depths) {
        return PreparationFailure{PreparationCode::kCapacity, "准备后的声速场超过网格预算"};
    }
    // 声速矩阵/轴，地形两数组、底质轴与五个double材料字段；同时包含原点外推列。
    return sizeof(double) * (columns * depths + columns + depths + 3 * bottomPoints) +
           sizeof(BottomMaterial) * bottomPoints;
}
std::variant<std::size_t, PreparationFailure> AcousticEnvironmentPreparer::EstimateEnvironmentSize(
    const environment::SectionEnvironmentPlan& plan
) const
{
    const auto columns = plan.soundSpeed.labelRange.size() + 1;
    const auto depths = plan.soundDepthCount;
    const auto bottomPoints = plan.bathymetry.labelRange.size();
    if (depths == 0 || columns > kMaxAcousticCells / depths || bottomPoints == 0 || bottomPoints > kMaxAcousticCells) {
        return PreparationFailure{PreparationCode::kCapacity, "原格式准备数组超过网格预算"};
    }
    // 大数组只保留一个方位；除准备后物理数组，还覆盖读取到转换期间的三个原float数组及首缺测索引。
    // 全方向采样计划及文件元数据另以 PlanningSize 固定计费，不乘窗口或角色数。
    return sizeof(double) * (columns * depths + columns + depths + 3 * bottomPoints) +
           sizeof(BottomMaterial) * bottomPoints + 3 * sizeof(float) * bottomPoints + sizeof(std::size_t) * columns;
}
std::variant<PreparedSection, PreparationFailure> AcousticEnvironmentPreparer::Prepare(std::size_t sectionIndex)
{
    const auto& request = m_plan.Parameters();
    if (sectionIndex >= request.bearings.size()) {
        return PreparationFailure{PreparationCode::kInvalidInput, "准备方位索引超出工况范围"};
    }
    if (std::holds_alternative<environment::SectionEnvironmentSession>(m_sources)) {
        return PrepareNative(sectionIndex);
    }
    const auto bearing = request.bearings[sectionIndex];
    auto solver = request.solver;
    if (solver.settings.boxRange == 0.0) {
        solver.settings.boxRange = request.maxRange + 1000.0;
    }
    if (!std::isfinite(solver.settings.boxRange) || solver.settings.boxRange <= request.maxRange ||
        solver.settings.boxRange > 10000000.0) {
        return PreparationFailure{PreparationCode::kInvalidInput, "传播箱体范围必须大于接收范围"};
    }
    const environment::GeographicSection sampledSection{
        request.longitude, request.latitude, bearing, solver.settings.boxRange
    };
    auto sampled = ReadSources(sampledSection);
    if (const auto* failure = std::get_if<PreparationFailure>(&sampled)) {
        return *failure;
    }
    auto sources = std::get<Sources>(std::move(sampled));
    auto parameters = Parameters();
    parameters.solver = std::move(solver);
    parameters.bottomRange = m_environment.bottomRange;
    parameters.bottomMaterials = m_environment.bottomMaterials;
    auto preparation = Preparation({std::move(sources.soundProvenance), std::move(sources.bathymetryProvenance)});
    preparation.provenance.push_back(
        DataSourceRecord{"caller.bottom", "bottom.explicit.db_per_wavelength.g_per_cm3", "caller.supplied", 0, false}
    );
    // 完整计划和文件读取权留在插件，模块只接收拥有的物理断面及原序的角色深度。
    return acoustic::PrepareSection(
        std::move(sources.sound), std::move(sources.elevation), std::move(parameters), std::move(preparation)
    );
}
acoustic::SectionPreparationParameters AcousticEnvironmentPreparer::Parameters() const
{
    const auto& request = m_plan.Parameters();
    acoustic::SectionPreparationParameters parameters;
    parameters.frequency = request.frequency;
    parameters.sourceDepths.reserve(m_plan.Sources().size());
    for (const auto& source : m_plan.Sources()) {
        parameters.sourceDepths.push_back(source.sourceDepth);
    }
    parameters.maxRange = request.maxRange;
    parameters.rangeStep = request.rangeStep;
    parameters.depthStep = request.depthStep;
    parameters.solver = request.solver;
    if (parameters.solver.settings.boxRange == 0.0) {
        parameters.solver.settings.boxRange = request.maxRange + 1000.0;
    }
    if (m_plan.ApplyObservation()) {
        parameters.observation = m_environment.observation;
    }
    return parameters;
}
acoustic::PreparationRecord AcousticEnvironmentPreparer::Preparation(std::vector<environment::SourceRecord> sources
) const
{
    acoustic::PreparationRecord preparation;
    preparation.provenance.reserve(sources.size());
    for (auto& source : sources) {
        preparation.provenance.push_back(DataSourceRecord{
            std::move(source.datasetId), std::move(source.quantity), std::move(source.fingerprint), source.timeIndex,
            false
        });
    }
    if (!m_plan.ApplyObservation() && m_environment.observation) {
        preparation.warnings.emplace_back("单源模式未应用观测修正");
    }
    return preparation;
}
std::variant<PreparedSection, PreparationFailure> AcousticEnvironmentPreparer::PrepareNative(std::size_t sectionIndex)
{
    auto& session = std::get<environment::SectionEnvironmentSession>(m_sources);
    auto sampled = session.ReadSection(sectionIndex);
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&sampled)) {
        return ReadFailure(*failure);
    }
    auto section = std::get<environment::EnvironmentSection>(std::move(sampled));
    auto parameters = Parameters();
    auto& materials = section.materials;
    const auto points = materials.range.size();
    if (points != materials.compressionalSpeed.size() || points != materials.attenuation.size() ||
        points != materials.density.size() || materials.range != section.bathymetry.range) {
        return PreparationFailure{PreparationCode::kDataError, "原格式三材料与地形采样槽不一致"};
    }
    parameters.bottomRange = std::move(materials.range);
    parameters.bottomMaterials.reserve(points);
    for (std::size_t index = 0; index < points; ++index) {
        // 原float精确拓宽，不在读取接入阶段实施NaN默认或衰减转换；非法值仍由原物理合同拒绝。
        parameters.bottomMaterials.push_back(BottomMaterial{
            materials.compressionalSpeed[index], materials.attenuation[index], 0.0, 0.0, materials.density[index]
        });
    }
    auto preparation = Preparation(session.Sources());
    if (const auto failure = VerifyData()) {
        return *failure;
    }
    // 正水深交给唯一typed适配；插件不做abs、取负或再次采样。两个角色共用本次拥有的读取结果。
    return acoustic::PrepareSection(
        std::move(section.soundSpeed), std::move(section.bathymetry), std::move(parameters), std::move(preparation)
    );
}

std::variant<AcousticOrigin, PreparationFailure> AcousticEnvironmentPreparer::InspectOrigin()
{
    auto* session = std::get_if<environment::SectionEnvironmentSession>(&m_sources);
    if (!session) {
        return PreparationFailure{PreparationCode::kInvalidInput, "原工况起点要求明确原格式读取会话"};
    }
    if (!m_originSection) {
        auto result = ReadCaseSection(0);
        if (const auto* failure = std::get_if<PreparationFailure>(&result)) {
            return *failure;
        }
        m_originSection.emplace(std::get<CaseSection>(std::move(result)));
    }
    const auto& section = m_originSection.value().environment;
    if (section.soundSpeed.speed.empty() || section.bathymetry.waterDepth.empty()) {
        return PreparationFailure{PreparationCode::kDataError, "原工况第一方向起点没有完整读取值"};
    }
    return AcousticOrigin{section.soundSpeed.speed.front(), section.bathymetry.waterDepth.front()};
}
std::variant<AcousticEnvironmentPreparer::CaseSection, PreparationFailure> AcousticEnvironmentPreparer::ReadCaseSection(
    std::size_t sectionIndex
)
{
    auto* session = std::get_if<environment::SectionEnvironmentSession>(&m_sources);
    if (!session) {
        return PreparationFailure{PreparationCode::kInvalidInput, "原工况必须使用明确的原格式读取会话"};
    }
    if (const auto failure = VerifyData()) {
        return *failure;
    }
    std::optional<CaseSection> section;
    if (sectionIndex == 0 && m_originSection) {
        section.emplace(std::move(m_originSection.value()));
        m_originSection.reset();
    } else {
        auto result = session->ReadSection(sectionIndex);
        if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&result)) {
            return ReadFailure(*failure);
        }
        section.emplace(
            CaseSection{std::get<environment::EnvironmentSection>(std::move(result)), Preparation(session->Sources())}
        );
        if (const auto failure = ApplyCaseObservation(section.value())) {
            return *failure;
        }
    }
    if (const auto failure = VerifyData()) {
        return *failure;
    }
    return std::move(section.value());
}
std::optional<PreparationFailure> AcousticEnvironmentPreparer::ApplyCaseObservation(CaseSection& section) const
{
    if (m_plan.ApplyObservation() && m_environment.observation) {
        if (const auto failure = acoustic::ApplySoundSpeedObservation(
                section.environment.soundSpeed, m_environment.observation.value()
            )) {
            return failure;
        }
        if (!section.preparation.provenance.empty()) {
            section.preparation.provenance.front().observationsApplied = true;
        }
    }
    return std::nullopt;
}
std::variant<PreparedSection, PreparationFailure> AcousticEnvironmentPreparer::PrepareCaseSection(
    CaseSection section, std::vector<double> sourceDepths
) const
{
    auto parameters = Parameters();
    // 原顺序先同化后判起点，读取值已由同一核修正；此处不得重复同化。
    if (!section.preparation.provenance.empty() && section.preparation.provenance.front().observationsApplied) {
        parameters.observation.reset();
    }
    // 这里只准备一次环境；实际角色深度和阵元由PrepareSource在编码前最后安装。
    parameters.sourceDepths = std::move(sourceDepths);
    auto& materials = section.environment.materials;
    const auto points = materials.range.size();
    if (points != materials.compressionalSpeed.size() || points != materials.attenuation.size() ||
        points != materials.density.size() || materials.range != section.environment.bathymetry.range) {
        return PreparationFailure{PreparationCode::kDataError, "原格式三材料与地形采样槽不一致"};
    }
    parameters.bottomRange = materials.range;
    parameters.bottomMaterials.reserve(points);
    for (std::size_t index = 0; index < points; ++index) {
        const auto speed = materials.compressionalSpeed[index];
        const auto attenuation = materials.attenuation[index];
        const auto density = materials.density[index];
        // 只替换原NaN，有限异常与Inf不冒充默认；初始缓冲0.80与此装配0.5是不同阶段。
        parameters.bottomMaterials.push_back(BottomMaterial{
            std::isnan(speed) ? 1600.0 : static_cast<double>(speed),
            std::isnan(attenuation) ? 0.5 : static_cast<double>(attenuation), 0.0, 0.0,
            std::isnan(density) ? 1.8 : static_cast<double>(density)
        });
    }
    if (const auto failure = VerifyData()) {
        return *failure;
    }
    auto prepared =
        acoustic::PrepareSection(std::move(section.environment), std::move(parameters), std::move(section.preparation));
    if (const auto failure = VerifyData()) {
        return *failure;
    }
    return prepared;
}

std::variant<AcousticEnvironmentPreparer::Sources, PreparationFailure> AcousticEnvironmentPreparer::ReadSources(
    const environment::GeographicSection& section
)
{
    if (const auto failure = VerifyData()) {
        return *failure;
    }
    auto& sources = std::get<GenericSources>(m_sources);
    auto soundRead = sources.reader->ReadSection(sources.soundSpec, section, environment::SamplingRule::kGlobalFast);
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&soundRead)) {
        return ReadFailure(*failure);
    }
    auto bathymetryRead =
        sources.reader->ReadSection(sources.bathymetrySpec, section, environment::SamplingRule::kGlobalFast);
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&bathymetryRead)) {
        return ReadFailure(*failure);
    }
    auto soundResult = std::get<environment::EnvironmentReadResult>(std::move(soundRead));
    auto bathymetryResult = std::get<environment::EnvironmentReadResult>(std::move(bathymetryRead));
    if (soundResult.provenance.fingerprint != sources.soundFingerprint ||
        bathymetryResult.provenance.fingerprint != sources.bathymetryFingerprint) {
        return PreparationFailure{PreparationCode::kDataError, "计算期间数据文件身份变化，整次声学计算失败"};
    }
    if (const auto failure = VerifyData()) {
        return *failure;
    }
    auto sound = std::get<environment::SoundSpeedSection>(std::move(soundResult.field));
    auto elevation = std::get<environment::ElevationSection>(std::move(bathymetryResult.field));
    return Sources{
        std::move(sound), std::move(elevation), std::move(soundResult.provenance),
        std::move(bathymetryResult.provenance)
    };
}
}  // namespace dcp::acoustic_plugin

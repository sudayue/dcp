
#include "AcousticEnvironmentPreparer.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

#include "SoundSpeedAssimilation.h"
#include "acoustic/InputContract.h"

namespace dcp::acoustic {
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

std::optional<PreparationFailure> NormalizeSoundSpeed(environment::SoundSpeedSection& sound, bool& tailFilled)
{
    const auto columns = sound.rangeM.size();
    if (columns < 2 || sound.depthM.size() < 2 || sound.depthM.front() != 0.0 ||
        sound.speedMps.size() != columns * sound.depthM.size()) {
        return PreparationFailure{PreparationCode::kDataError, "直接声速剖面维度或海面覆盖无效"};
    }
    for (std::size_t column = 0; column < columns; ++column) {
        double previous = sound.speedMps[column];
        if (!std::isfinite(previous) || previous <= 0.0 || previous > 20000.0) {
            return PreparationFailure{PreparationCode::kDataError, "声速剖面顶层缺测，不能推断为有效海水"};
        }
        bool tail = false;
        for (std::size_t depth = 1; depth < sound.depthM.size(); ++depth) {
            auto& speed = sound.speedMps[depth * columns + column];
            if (!std::isfinite(speed)) {
                tail = true;
            }
            if (tail) {
                speed = previous;
                tailFilled = true;
            }
            if (speed <= 0.0 || speed > 20000.0) {
                return PreparationFailure{PreparationCode::kDataError, "声速剖面含无效物理值"};
            }
            previous = speed;
        }
    }
    return std::nullopt;
}

}  // namespace

struct AcousticEnvironmentPreparer::Sources
{
    environment::SoundSpeedSection sound;
    environment::ElevationSection elevation;
    environment::SourceRecord soundProvenance;
    environment::SourceRecord bathymetryProvenance;
    bool tailFilled = false;
    bool observationsApplied = false;
    double maximumDepth = 0.0;
};

std::size_t PreparedSection::EnvironmentBytes() const
{
    const auto& medium = input.medium;
    return sizeof(double) *
               (medium.soundSpeed.speedMps.size() + medium.soundSpeed.depthM.size() + medium.soundSpeed.rangeM.size() +
                medium.bathymetry.rangeM.size() + medium.bathymetry.waterDepthM.size() + medium.bottomRangeM.size()) +
           sizeof(BottomMaterial) * medium.bottomMaterials.size();
}
AcousticEnvironmentPreparer::AcousticEnvironmentPreparer(
    environment::EnvironmentReader& reader, const EnvironmentOptions& environment, const CalculationPlan& plan,
    environment::DatasetSpec soundSpec, environment::DatasetSpec bathymetrySpec
)
    : m_reader(reader)
    , m_environment(environment)
    , m_plan(plan)
    , m_soundSpec(std::move(soundSpec))
    , m_bathymetrySpec(std::move(bathymetrySpec))
{
}
std::variant<AcousticEnvironmentPreparer, PreparationFailure> AcousticEnvironmentPreparer::Create(
    environment::EnvironmentReader& reader, const EnvironmentOptions& options, const CalculationPlan& plan
)
{
    if (options.bottomMaterials.empty() || options.bottomMaterials.size() > 65536 ||
        options.bottomRangeM.size() > 65536 ||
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
        reader, options, plan, std::get<environment::DatasetSpec>(std::move(soundSpec)),
        std::get<environment::DatasetSpec>(std::move(bottomSpec))
    );
    auto sound = reader.Inspect(preparer.m_soundSpec);
    auto bathymetry = reader.Inspect(preparer.m_bathymetrySpec);
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&sound)) {
        return PreparationFailure{PreparationCode::kDataError, failure->message};
    }
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&bathymetry)) {
        return PreparationFailure{PreparationCode::kDataError, failure->message};
    }
    const auto& soundInfo = std::get<environment::DatasetInfo>(sound);
    const auto& bathymetryInfo = std::get<environment::DatasetInfo>(bathymetry);
    preparer.m_soundFingerprint = soundInfo.fingerprint;
    preparer.m_bathymetryFingerprint = bathymetryInfo.fingerprint;
    auto resultBytes = preparer.EstimateResultBytes(soundInfo);
    if (const auto* failure = std::get_if<PreparationFailure>(&resultBytes)) {
        return *failure;
    }
    auto environmentBytes = preparer.EstimateEnvironmentBytes(soundInfo, bathymetryInfo);
    if (const auto* failure = std::get_if<PreparationFailure>(&environmentBytes)) {
        return *failure;
    }
    preparer.m_resultBytes = std::get<std::size_t>(resultBytes);
    preparer.m_environmentBytes = std::get<std::size_t>(environmentBytes);
    // 两份文件分别检查后仍可能变化，成功交付前复核共同冻结的身份。
    if (const auto failure = preparer.VerifyData()) {
        return *failure;
    }
    return preparer;
}
std::optional<PreparationFailure> AcousticEnvironmentPreparer::VerifyData() const
{
    const auto verify = [this](
                            const environment::DatasetSpec& spec, const std::string& fingerprint
                        ) -> std::optional<PreparationFailure> {
        auto inspected = m_reader.Inspect(spec);
        if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&inspected)) {
            return PreparationFailure{PreparationCode::kDataError, failure->message};
        }
        if (std::get<environment::DatasetInfo>(inspected).fingerprint != fingerprint) {
            return PreparationFailure{PreparationCode::kDataError, "计算期间数据文件身份变化，整次声学计算失败"};
        }
        return std::nullopt;
    };
    if (const auto failure = verify(m_soundSpec, m_soundFingerprint)) {
        return failure;
    }
    return verify(m_bathymetrySpec, m_bathymetryFingerprint);
}
std::variant<std::size_t, PreparationFailure> AcousticEnvironmentPreparer::EstimateResultBytes(
    const environment::DatasetInfo& info
) const
{
    if (info.depthM.empty()) {
        return PreparationFailure{PreparationCode::kDataError, "所选声速数据没有深度轴"};
    }
    const auto& request = m_plan.Parameters();
    const auto maximumDepthM = info.depthM.back();
    const auto ranges = std::floor(request.maxRangeM / request.rangeStepM) + 1.0;
    const auto depths = std::floor(maximumDepthM / request.depthStepM) + 1.0;
    if (!std::isfinite(maximumDepthM) || maximumDepthM <= 0.0 || maximumDepthM > 100000.0 || !std::isfinite(ranges) ||
        !std::isfinite(depths) || ranges > 65536.0 || depths > 65536.0) {
        return PreparationFailure{PreparationCode::kCapacity, "按所选声速覆盖深度预留的结果网格超过预算"};
    }
    const ReceiverGrid grid{0.0, request.maxRangeM, static_cast<std::size_t>(ranges),
                            0.0, maximumDepthM,     static_cast<std::size_t>(depths)};
    const auto bytes = InputContract::ResultBytes(grid);
    if (!bytes) {
        return PreparationFailure{PreparationCode::kCapacity, "按所选声速覆盖深度预留的结果网格超过预算"};
    }
    return *bytes;
}
std::variant<std::size_t, PreparationFailure> AcousticEnvironmentPreparer::EstimateEnvironmentBytes(
    const environment::DatasetInfo& soundInfo, const environment::DatasetInfo& bathymetryInfo
) const
{
    const auto& request = m_plan.Parameters();
    const auto boxRangeM = request.solver.boxRangeM == 0.0 ? request.maxRangeM + 1000.0 : request.solver.boxRangeM;
    const environment::GeographicSection section{
        request.longitudeDeg, request.latitudeDeg, request.bearingsDeg.front(), boxRangeM
    };
    auto soundSamples = environment::SampleSection(soundInfo, section, environment::SamplingRule::kGlobalFast);
    auto bottomSamples = environment::SampleSection(bathymetryInfo, section, environment::SamplingRule::kGlobalFast);
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&soundSamples)) {
        return ReadFailure(*failure);
    }
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&bottomSamples)) {
        return ReadFailure(*failure);
    }
    const auto columns = std::get<environment::GeographicSamples>(soundSamples).rangeM.size() + 1;
    const auto depths = soundInfo.depthM.size();
    const auto bottomPoints = std::get<environment::GeographicSamples>(bottomSamples).rangeM.size();
    if (depths == 0 || columns > kMaxAcousticCells / depths) {
        return PreparationFailure{PreparationCode::kCapacity, "准备后的声速场超过网格预算"};
    }
    // 声速矩阵/轴，地形两数组、底质轴与五个double材料字段；同时包含原点外推列。
    return sizeof(double) * (columns * depths + columns + depths + 3 * bottomPoints) +
           sizeof(BottomMaterial) * bottomPoints;
}
std::variant<PreparedSection, PreparationFailure> AcousticEnvironmentPreparer::Prepare(double bearingDeg)
{
    const auto& request = m_plan.Parameters();
    const environment::GeographicSection section{
        request.longitudeDeg, request.latitudeDeg, bearingDeg, request.maxRangeM
    };
    const auto& options = m_environment;
    const auto rangeStepM = request.rangeStepM;
    const auto depthStepM = request.depthStepM;
    auto solver = request.solver;
    if (solver.boxRangeM == 0.0) {
        solver.boxRangeM = section.maxRangeM + 1000.0;
    }
    if (!std::isfinite(solver.boxRangeM) || solver.boxRangeM <= section.maxRangeM || solver.boxRangeM > 10000000.0) {
        return PreparationFailure{PreparationCode::kInvalidInput, "传播箱体范围必须大于接收范围"};
    }
    auto sampledSection = section;
    sampledSection.maxRangeM = solver.boxRangeM;
    auto sampled = ReadSources(sampledSection);
    if (const auto* failure = std::get_if<PreparationFailure>(&sampled)) {
        return *failure;
    }
    auto sources = std::get<Sources>(std::move(sampled));
    if (const auto failure = CorrectSources(sources, options, m_plan.ApplyObservation())) {
        return *failure;
    }
    auto configured = Configure(sources, section, rangeStepM, depthStepM, std::move(solver), m_plan.Sources());
    if (const auto* failure = std::get_if<PreparationFailure>(&configured)) {
        return *failure;
    }
    auto& result = std::get<PreparedSection>(configured);
    result.input.frequencyHz = request.frequencyHz;
    result.input.sourceDepthM = m_plan.Sources().front().sourceDepthM;
    if (!m_plan.ApplyObservation() && options.observation) {
        result.preparation.warnings.emplace_back("单源模式未应用观测修正");
    }
    auto assembled = Assemble(std::move(sources), options, std::move(result));
    if (auto* failure = std::get_if<PreparationFailure>(&assembled)) {
        return *failure;
    }
    auto& prepared = std::get<PreparedSection>(assembled);
    auto checked = InputContract::Check(prepared.input);
    if (const auto* failure = std::get_if<InputFailure>(&checked)) {
        return PreparationFailure{PreparationCode::kInvalidInput, failure->message};
    }
    prepared.effective = std::get<InputContract>(checked);
    return assembled;
}

std::variant<AcousticEnvironmentPreparer::Sources, PreparationFailure> AcousticEnvironmentPreparer::ReadSources(
    const environment::GeographicSection& section
)
{
    if (const auto failure = VerifyData()) {
        return *failure;
    }
    auto soundRead = m_reader.ReadSection(m_soundSpec, section, environment::SamplingRule::kGlobalFast);
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&soundRead)) {
        return ReadFailure(*failure);
    }
    auto bathymetryRead = m_reader.ReadSection(m_bathymetrySpec, section, environment::SamplingRule::kGlobalFast);
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&bathymetryRead)) {
        return ReadFailure(*failure);
    }
    auto soundResult = std::get<environment::EnvironmentReadResult>(std::move(soundRead));
    auto bathymetryResult = std::get<environment::EnvironmentReadResult>(std::move(bathymetryRead));
    if (soundResult.provenance.fingerprint != m_soundFingerprint ||
        bathymetryResult.provenance.fingerprint != m_bathymetryFingerprint) {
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
std::optional<PreparationFailure> AcousticEnvironmentPreparer::CorrectSources(
    Sources& sources, const EnvironmentOptions& options, bool applyObservation
)
{
    if (const auto failure = NormalizeSoundSpeed(sources.sound, sources.tailFilled)) {
        return *failure;
    }
    if (applyObservation && options.observation) {
        if (const auto failure = ApplySoundSpeedObservation(sources.sound, *options.observation)) {
            return *failure;
        }
        sources.observationsApplied = true;
    }
    for (auto& value : sources.elevation.elevationM) {
        if (!std::isfinite(value) || value > -10.0) {
            return PreparationFailure{PreparationCode::kDataError, "断面包含陆地、浅于 10 m 的区域或缺测地形"};
        }
        value = -value;
        sources.maximumDepth = std::max(sources.maximumDepth, value);
    }
    return std::nullopt;
}
std::variant<PreparedSection, PreparationFailure> AcousticEnvironmentPreparer::Configure(
    const Sources& sources, const environment::GeographicSection& section, double rangeStepM, double depthStepM,
    SolverParameters solver, const std::vector<PlannedSource>& sourcesToSolve
)
{
    if (sources.sound.depthM.back() < sources.maximumDepth || sources.sound.rangeM.back() < solver.boxRangeM ||
        sources.elevation.rangeM.size() < 2 || sources.elevation.rangeM.back() < section.maxRangeM) {
        return PreparationFailure{PreparationCode::kDataError, "采样环境未覆盖传播箱体或海水边界"};
    }
    for (const auto& source : sourcesToSolve) {
        if (const auto failure = InputContract::CheckSource(
                source.sourceDepthM, sources.elevation.elevationM.front(), solver.verticalArray
            )) {
            return PreparationFailure{PreparationCode::kInvalidInput, failure->message};
        }
    }
    if (solver.boxDepthM == 0.0) {
        solver.boxDepthM = sources.sound.depthM.back() + 500.0;
    }
    if (!std::isfinite(solver.boxDepthM) || solver.boxDepthM <= sources.maximumDepth || solver.boxDepthM > 100000.0) {
        return PreparationFailure{PreparationCode::kInvalidInput, "传播箱体深度不足或超出边界"};
    }
    const double ranges = std::floor(section.maxRangeM / rangeStepM) + 1.0;
    const double depths = std::floor(sources.maximumDepth / depthStepM) + 1.0;
    if (!std::isfinite(ranges) || !std::isfinite(depths) || ranges > 65536.0 || depths > 65536.0 ||
        ranges * depths > static_cast<double>(kMaxAcousticCells) ||
        sources.sound.depthM.size() > kMaxAcousticCells / (sources.sound.rangeM.size() + 1)) {
        return PreparationFailure{PreparationCode::kCapacity, "接收或声速网格超出 2097152 点预算"};
    }
    PreparedSection result;
    if (sources.tailFilled) {
        result.preparation.warnings.emplace_back("声速剖面缺测尾部已按最后有效声速填补");
    }
    if (solver.verticalArray.enabled && solver.fieldMode != FieldMode::kCoherent) {
        result.preparation.warnings.emplace_back("垂直阵计算已采用相干声场");
    }
    if (solver.soundSpeedInterpolation != SoundSpeedInterpolation::kQuadratic) {
        result.preparation.warnings.emplace_back("二维声速断面已采用原入口的二次插值");
    }
    result.input.grid = {0.0, section.maxRangeM,    static_cast<std::size_t>(ranges),
                         0.0, sources.maximumDepth, static_cast<std::size_t>(depths)};
    result.input.solver = std::move(solver);
    return result;
}
std::variant<PreparedSection, PreparationFailure> AcousticEnvironmentPreparer::Assemble(
    Sources sources, const EnvironmentOptions& options, PreparedSection result
)
{
    result.input.medium.bathymetry = {std::move(sources.elevation.rangeM), std::move(sources.elevation.elevationM)};
    result.input.medium.bottomRangeM = result.input.medium.bathymetry.rangeM;
    if (options.bottomRangeM.empty() && options.bottomMaterials.size() == 1) {
        result.input.medium.bottomMaterials.assign(
            result.input.medium.bottomRangeM.size(), options.bottomMaterials.front()
        );
    } else if (options.bottomRangeM == result.input.medium.bottomRangeM &&
               options.bottomMaterials.size() == options.bottomRangeM.size()) {
        result.input.medium.bottomMaterials = options.bottomMaterials;
    } else {
        return PreparationFailure{PreparationCode::kInvalidInput, "底质剖面必须与实际地形采样轴一一对应"};
    }
    // 原入口的 -20000 km 声速外推列；复制原点值，不改变后续采样列与数值运算顺序。
    const auto originalColumns = sources.sound.rangeM.size();
    std::vector<double> values;
    values.reserve(sources.sound.depthM.size() * (originalColumns + 1));
    for (std::size_t depth = 0; depth < sources.sound.depthM.size(); ++depth) {
        const auto start = sources.sound.speedMps.begin() + static_cast<std::ptrdiff_t>(depth * originalColumns);
        values.push_back(*start);
        values.insert(values.end(), start, start + static_cast<std::ptrdiff_t>(originalColumns));
    }
    sources.sound.rangeM.insert(sources.sound.rangeM.begin(), -20000000.0);
    sources.sound.speedMps = std::move(values);
    result.input.medium.soundSpeed = {
        std::move(sources.sound.rangeM), std::move(sources.sound.depthM), std::move(sources.sound.speedMps)
    };
    result.preparation.provenance.reserve(3);
    result.preparation.provenance.push_back(DataSourceRecord{
        std::move(sources.soundProvenance.datasetId), std::move(sources.soundProvenance.quantity),
        std::move(sources.soundProvenance.fingerprint), sources.soundProvenance.timeIndex, sources.observationsApplied
    });
    result.preparation.provenance.push_back(DataSourceRecord{
        std::move(sources.bathymetryProvenance.datasetId), std::move(sources.bathymetryProvenance.quantity),
        std::move(sources.bathymetryProvenance.fingerprint), sources.bathymetryProvenance.timeIndex, false
    });
    result.preparation.provenance.push_back(
        DataSourceRecord{"caller.bottom", "bottom.explicit.db_per_wavelength.g_per_cm3", "caller.supplied", 0, false}
    );
    return result;
}
}  // namespace dcp::acoustic

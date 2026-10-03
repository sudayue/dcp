#include "AcousticEnvironmentPreparer.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

#include "SoundSpeedAssimilation.h"

namespace dcp::acoustic {
namespace {
constexpr std::size_t kMaxCells = 2 * 1024 * 1024;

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

bool ValidMaterial(const BottomMaterial& material)
{
    return std::isfinite(material.compressionalSpeedMps) && material.compressionalSpeedMps > 0.0 &&
           material.compressionalSpeedMps <= 20000.0 && std::isfinite(material.shearSpeedMps) &&
           material.shearSpeedMps >= 0.0 && material.shearSpeedMps <= 20000.0 &&
           std::isfinite(material.densityGPerCm3) && material.densityGPerCm3 > 0.0 &&
           material.densityGPerCm3 <= 100.0 && std::isfinite(material.compressionalAttenuationDbPerWavelength) &&
           material.compressionalAttenuationDbPerWavelength >= 0.0 &&
           std::isfinite(material.shearAttenuationDbPerWavelength) && material.shearAttenuationDbPerWavelength >= 0.0;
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

bool ValidSource(double depth, double waterDepth, const VerticalArrayParameters& array)
{
    if (!std::isfinite(depth) || depth <= 0.0 || depth >= waterDepth) {
        return false;
    }
    if (!array.enabled) {
        return true;
    }
    const auto count = array.elementDepthsM.empty() ? array.elementCount : array.elementDepthsM.size();
    if (count == 0 || count > 64 || !std::isfinite(array.elementSpacingM) || array.elementSpacingM <= 0.0) {
        return false;
    }
    for (std::size_t index = 0; index < count; ++index) {
        double elementDepth =
            depth + (static_cast<double>(index) - 0.5 * static_cast<double>(count - 1)) * array.elementSpacingM;
        if (!array.elementDepthsM.empty()) {
            elementDepth = array.elementDepthsM[index];
        }
        if (!std::isfinite(elementDepth) || elementDepth <= 0.0 || elementDepth >= waterDepth) {
            return false;
        }
    }
    return true;
}
}  // namespace

struct AcousticEnvironmentPreparer::Sources
{
    environment::SoundSpeedSection sound;
    environment::ElevationSection elevation;
    environment::DataSourceRecord soundProvenance;
    environment::DataSourceRecord bathymetryProvenance;
    bool tailFilled = false;
    double maximumDepth = 0.0;
};

AcousticEnvironmentPreparer::AcousticEnvironmentPreparer(environment::EnvironmentReader& reader)
    : m_reader(reader)
{
}

std::variant<PreparedEnvironment, PreparationFailure> AcousticEnvironmentPreparer::Prepare(
    const environment::GeographicSection& section, const EnvironmentOptions& options, double rangeStepM,
    double depthStepM, SolverParameters solver, const std::vector<double>& sourceDepthsM, bool applyObservation
)
{
    if (!std::isfinite(section.maxRangeM) || section.maxRangeM <= 0.0 || section.maxRangeM > 1000000.0 ||
        !std::isfinite(rangeStepM) || rangeStepM <= 0.0 || !std::isfinite(depthStepM) || depthStepM <= 0.0 ||
        options.soundSpeed.layout != DatasetLayout::kDirectSoundSpeed ||
        options.bathymetry.layout != DatasetLayout::kGebco || sourceDepthsM.empty() || sourceDepthsM.size() > 2 ||
        options.bottomMaterials.empty() || options.bottomMaterials.size() > 65536 ||
        options.bottomRangeM.size() > 65536 ||
        !std::all_of(options.bottomMaterials.begin(), options.bottomMaterials.end(), ValidMaterial)) {
        return PreparationFailure{PreparationCode::kInvalidInput, "范围、网格、声源、显式底质或数据布局配置无效"};
    }
    auto soundSpec = environment::MakeDatasetSpec(options.soundSpeed);
    auto bathymetrySpec = environment::MakeDatasetSpec(options.bathymetry);
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&soundSpec)) {
        return ReadFailure(*failure);
    }
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&bathymetrySpec)) {
        return ReadFailure(*failure);
    }
    if (solver.boxRangeM == 0.0) {
        solver.boxRangeM = section.maxRangeM + 1000.0;
    }
    if (!std::isfinite(solver.boxRangeM) || solver.boxRangeM <= section.maxRangeM || solver.boxRangeM > 10000000.0) {
        return PreparationFailure{PreparationCode::kInvalidInput, "传播箱体范围必须大于接收范围"};
    }
    auto sampledSection = section;
    sampledSection.maxRangeM = solver.boxRangeM;
    auto sampled = ReadSources(
        sampledSection, std::get<environment::DatasetSpec>(soundSpec),
        std::get<environment::DatasetSpec>(bathymetrySpec)
    );
    if (const auto* failure = std::get_if<PreparationFailure>(&sampled)) {
        return *failure;
    }
    auto sources = std::get<Sources>(std::move(sampled));
    if (const auto failure = CorrectSources(sources, options, applyObservation)) {
        return *failure;
    }
    auto configured = Configure(sources, section, rangeStepM, depthStepM, std::move(solver), sourceDepthsM);
    if (const auto* failure = std::get_if<PreparationFailure>(&configured)) {
        return *failure;
    }
    return Assemble(std::move(sources), options, std::get<PreparedEnvironment>(std::move(configured)));
}

std::variant<AcousticEnvironmentPreparer::Sources, PreparationFailure> AcousticEnvironmentPreparer::ReadSources(
    const environment::GeographicSection& section, const environment::DatasetSpec& soundSpec,
    const environment::DatasetSpec& bathymetrySpec
)
{
    auto soundRead = m_reader.ReadSection(soundSpec, section, environment::SamplingRule::kGlobalFast);
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&soundRead)) {
        return ReadFailure(*failure);
    }
    auto bathymetryRead = m_reader.ReadSection(bathymetrySpec, section, environment::SamplingRule::kGlobalFast);
    if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&bathymetryRead)) {
        return ReadFailure(*failure);
    }
    auto soundResult = std::get<environment::EnvironmentReadResult>(std::move(soundRead));
    auto bathymetryResult = std::get<environment::EnvironmentReadResult>(std::move(bathymetryRead));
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
        sources.soundProvenance.observationsApplied = true;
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
std::variant<PreparedEnvironment, PreparationFailure> AcousticEnvironmentPreparer::Configure(
    const Sources& sources, const environment::GeographicSection& section, double rangeStepM, double depthStepM,
    SolverParameters solver, const std::vector<double>& sourceDepthsM
)
{
    if (sources.sound.depthM.back() < sources.maximumDepth || sources.sound.rangeM.back() < solver.boxRangeM ||
        sources.elevation.rangeM.size() < 2 || sources.elevation.rangeM.back() < section.maxRangeM) {
        return PreparationFailure{PreparationCode::kDataError, "采样环境未覆盖传播箱体或海水边界"};
    }
    for (const double depth : sourceDepthsM) {
        if (!ValidSource(depth, sources.elevation.elevationM.front(), solver.verticalArray)) {
            return PreparationFailure{PreparationCode::kInvalidInput, "声源或垂直阵阵元位于海面、海底或其外侧"};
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
        ranges * depths > static_cast<double>(kMaxCells) ||
        sources.sound.depthM.size() > kMaxCells / (sources.sound.rangeM.size() + 1)) {
        return PreparationFailure{PreparationCode::kCapacity, "接收或声速网格超出 2097152 点预算"};
    }
    PreparedEnvironment result;
    if (sources.tailFilled) {
        result.environment.warnings.emplace_back("声速剖面缺测尾部已按最后有效声速填补");
    }
    if (solver.verticalArray.enabled && solver.fieldMode != FieldMode::kCoherent) {
        result.environment.warnings.emplace_back("垂直阵计算已采用相干声场");
        solver.fieldMode = FieldMode::kCoherent;
    }
    if (solver.soundSpeedInterpolation != SoundSpeedInterpolation::kQuadratic) {
        result.environment.warnings.emplace_back("二维声速断面已采用原入口的二次插值");
    }
    solver.soundSpeedInterpolation = SoundSpeedInterpolation::kQuadratic;
    result.grid = {0.0, section.maxRangeM,    static_cast<std::size_t>(ranges),
                   0.0, sources.maximumDepth, static_cast<std::size_t>(depths)};
    result.solver = std::move(solver);
    return result;
}
std::variant<PreparedEnvironment, PreparationFailure> AcousticEnvironmentPreparer::Assemble(
    Sources sources, const EnvironmentOptions& options, PreparedEnvironment result
)
{
    result.environment.bathymetry = {std::move(sources.elevation.rangeM), std::move(sources.elevation.elevationM)};
    result.environment.bottomRangeM = result.environment.bathymetry.rangeM;
    if (options.bottomRangeM.empty() && options.bottomMaterials.size() == 1) {
        result.environment.bottomMaterials.assign(
            result.environment.bottomRangeM.size(), options.bottomMaterials.front()
        );
    } else if (options.bottomRangeM == result.environment.bottomRangeM &&
               options.bottomMaterials.size() == options.bottomRangeM.size()) {
        result.environment.bottomMaterials = options.bottomMaterials;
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
    result.environment.soundSpeed = std::move(sources.sound);
    result.environment.provenance = {
        std::move(sources.soundProvenance),
        std::move(sources.bathymetryProvenance),
        {"caller.bottom", "bottom.explicit.db_per_wavelength.g_per_cm3", "caller.supplied", 0, false}
    };
    return result;
}
}  // namespace dcp::acoustic

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <iterator>
#include <utility>

#include "acoustic/Acoustic.h"
#include "environment/Environment.h"

namespace dcp::acoustic {
namespace {
double RoundPhysicalValue(double value)
{
    // 原 FastAcField 固定六位小数再由实际求解器读回；数值转换而不是显示格式化。
    std::array<char, 512> encoded{};
    const auto written =
        std::to_chars(encoded.data(), encoded.data() + encoded.size(), value, std::chars_format::fixed, 6);
    if (written.ec != std::errc{}) {
        throw std::invalid_argument("物理值无法按原六位小数编码");
    }
    double result = 0.0;
    const auto read = std::from_chars(encoded.data(), written.ptr, result);
    if (read.ec != std::errc{} || read.ptr != written.ptr || !std::isfinite(result)) {
        throw std::invalid_argument("物理值无法按原六位小数解码");
    }
    return result;
}
void RoundPhysicalValues(std::vector<double>& values)
{
    for (auto& value : values) {
        value = RoundPhysicalValue(value);
    }
}
void RoundPhysicalInput(SectionInput& input)
{
    input.frequency = RoundPhysicalValue(input.frequency);
    input.sourceDepth = RoundPhysicalValue(input.sourceDepth);
    auto& grid = input.grid;
    grid.startRange = RoundPhysicalValue(grid.startRange);
    grid.endRange = RoundPhysicalValue(grid.endRange);
    grid.startDepth = RoundPhysicalValue(grid.startDepth);
    grid.endDepth = RoundPhysicalValue(grid.endDepth);
    auto& solver = input.solver;
    // 原配置 box.r 的单位是 km；必须先按该单位量化，不能在米值上等价猜测。
    solver.settings.boxRange = RoundPhysicalValue(solver.settings.boxRange / 1000.0) * 1000.0;
    solver.settings.boxDepth = RoundPhysicalValue(solver.settings.boxDepth);
    solver.settings.step = RoundPhysicalValue(solver.settings.step);
    solver.settings.minLaunchAngle = RoundPhysicalValue(solver.settings.minLaunchAngle);
    solver.settings.maxLaunchAngle = RoundPhysicalValue(solver.settings.maxLaunchAngle);
    solver.verticalArray.elementSpacing = RoundPhysicalValue(solver.verticalArray.elementSpacing);
    solver.verticalArray.actual.steeringAngle = RoundPhysicalValue(solver.verticalArray.actual.steeringAngle);
    RoundPhysicalValues(solver.verticalArray.actual.elementDepths);
    auto& medium = input.medium;
    RoundPhysicalValues(medium.soundSpeed.range);
    RoundPhysicalValues(medium.soundSpeed.depth);
    RoundPhysicalValues(medium.soundSpeed.speed);
    RoundPhysicalValues(medium.bathymetry.range);
    RoundPhysicalValues(medium.bathymetry.waterDepth);
    RoundPhysicalValues(medium.bottomRange);
    for (auto& material : medium.bottomMaterials) {
        material.compressionalSpeed = RoundPhysicalValue(material.compressionalSpeed);
        material.compressionalAttenuation = RoundPhysicalValue(material.compressionalAttenuation);
        material.shearSpeed = RoundPhysicalValue(material.shearSpeed);
        material.shearAttenuation = RoundPhysicalValue(material.shearAttenuation);
        material.density = RoundPhysicalValue(material.density);
    }
}
std::optional<PreparationFailure> NormalizeSoundSpeed(environment::SoundSpeedSection& sound, bool& tailFilled)
{
    const auto columns = sound.range.size();
    if (columns < 2 || sound.depth.size() < 2 || sound.depth.front() != 0.0 ||
        sound.speed.size() != columns * sound.depth.size()) {
        return PreparationFailure{PreparationCode::kDataError, "直接声速剖面维度或海面覆盖无效"};
    }
    for (std::size_t column = 0; column < columns; ++column) {
        double previous = sound.speed[column];
        if (!std::isfinite(previous) || previous <= 0.0) {
            return PreparationFailure{PreparationCode::kDataError, "声速剖面顶层缺测，不能推断为有效海水"};
        }
        bool tail = false;
        for (std::size_t depth = 1; depth < sound.depth.size(); ++depth) {
            auto& speed = sound.speed[depth * columns + column];
            if (!std::isfinite(speed)) {
                tail = true;
            }
            if (tail) {
                speed = previous;
                tailFilled = true;
            }
            if (speed <= 0.0) {
                return PreparationFailure{PreparationCode::kDataError, "声速剖面含无效物理值"};
            }
            previous = speed;
        }
    }
    return std::nullopt;
}

/** 一次纯物理准备拥有全部输入；文件身份和角色选择由调用者负责。 */
class SectionPreparation
{
public:
    SectionPreparation(
        environment::SoundSpeedSection sound, environment::ElevationSection elevation,
        SectionPreparationParameters parameters, PreparationRecord preparation
    )
        : m_sound(std::move(sound))
        , m_elevation(std::move(elevation))
        , m_parameters(std::move(parameters))
        , m_preparation(std::move(preparation))
    {
    }

    SectionPreparation(
        environment::EnvironmentSection sampled, SectionPreparationParameters parameters, PreparationRecord preparation
    )
        : SectionPreparation(
              std::move(sampled.soundSpeed),
              environment::ElevationSection{
                  std::move(sampled.bathymetry.range), std::move(sampled.bathymetry.waterDepth)
              },
              std::move(parameters), std::move(preparation)
          )
    {
        m_hasCompleteSamples = true;
        m_validSoundDepthCounts = std::move(sampled.validSoundDepthCounts);
        m_materialRange = std::move(sampled.materials.range);
        m_materialCounts = {
            sampled.materials.compressionalSpeed.size(), sampled.materials.attenuation.size(),
            sampled.materials.density.size()
        };
        for (auto& value : m_elevation.elevation) {
            value = -value;
        }
    }

    std::variant<PreparedSection, PreparationFailure> Run()
    {
        if (m_parameters.sourceDepths.empty() || !std::isfinite(m_parameters.frequency) ||
            m_parameters.frequency <= 0.0 || !std::isfinite(m_parameters.maxRange) || m_parameters.maxRange <= 0.0 ||
            !std::isfinite(m_parameters.rangeStep) || m_parameters.rangeStep <= 0.0 ||
            !std::isfinite(m_parameters.depthStep) || m_parameters.depthStep <= 0.0 ||
            m_elevation.range.size() != m_elevation.elevation.size() || m_elevation.elevation.empty()) {
            return PreparationFailure{PreparationCode::kInvalidInput, "物理准备参数或环境维度无效"};
        }
        auto solver = m_parameters.solver;
        if (solver.settings.boxRange == 0.0) {
            solver.settings.boxRange = m_parameters.maxRange + 1000.0;
        }
        if (!std::isfinite(solver.settings.boxRange) || solver.settings.boxRange <= m_parameters.maxRange ||
            solver.settings.boxRange > 10000000.0) {
            return PreparationFailure{PreparationCode::kInvalidInput, "传播箱体范围必须大于接收范围"};
        }
        if (const auto failure = CorrectSources()) {
            return *failure;
        }
        auto configured = Configure(std::move(solver));
        if (const auto* failure = std::get_if<PreparationFailure>(&configured)) {
            return *failure;
        }
        auto& result = std::get<PreparedSection>(configured);
        result.input.frequency = m_parameters.frequency;
        result.input.sourceDepth = m_parameters.sourceDepths.front();
        auto warnings = std::move(result.preparation.warnings);
        warnings.insert(
            warnings.end(), std::make_move_iterator(m_preparation.warnings.begin()),
            std::make_move_iterator(m_preparation.warnings.end())
        );
        m_preparation.warnings = std::move(warnings);
        result.preparation = std::move(m_preparation);
        if (m_observationsApplied && !result.preparation.provenance.empty()) {
            result.preparation.provenance.front().observationsApplied = true;
        }
        if (const auto failure = Assemble(result)) {
            return *failure;
        }
        if (m_hasCompleteSamples) {
            try {
                RoundPhysicalInput(result.input);
            } catch (const std::invalid_argument& failure) {
                return PreparationFailure{PreparationCode::kDataError, failure.what()};
            }
        }
        auto checked = InputContract::Check(result.input);
        if (const auto* failure = std::get_if<InputFailure>(&checked)) {
            return PreparationFailure{PreparationCode::kInvalidInput, failure->message};
        }
        result.effective = std::get<InputContract>(checked);
        return configured;
    }

private:
    std::optional<PreparationFailure> CorrectSources()
    {
        if (m_hasCompleteSamples) {
            if (m_sound.range.size() < 2 || m_sound.depth.size() < 2 ||
                m_sound.speed.size() != m_sound.range.size() * m_sound.depth.size() ||
                m_validSoundDepthCounts.size() != m_sound.range.size() ||
                !std::all_of(
                    m_validSoundDepthCounts.begin(), m_validSoundDepthCounts.end(),
                    [this](auto count) { return count <= m_sound.depth.size(); }
                ) ||
                m_materialRange != m_elevation.range ||
                !std::all_of(m_materialCounts.begin(), m_materialCounts.end(), [this](auto count) {
                    return count == m_elevation.range.size();
                })) {
                return PreparationFailure{PreparationCode::kDataError, "完整原采样矩阵或材料轴不完整"};
            }
        } else {
            if (const auto failure = NormalizeSoundSpeed(m_sound, m_tailFilled)) {
                return failure;
            }
        }
        if (m_parameters.observation) {
            if (const auto failure = ApplySoundSpeedObservation(m_sound, *m_parameters.observation)) {
                return failure;
            }
            m_observationsApplied = true;
        }
        for (auto& value : m_elevation.elevation) {
            if (!std::isfinite(value) || (m_hasCompleteSamples ? value > 0.0 : value > -10.0)) {
                return PreparationFailure{PreparationCode::kDataError, "断面包含陆地、浅于 10 m 的区域或缺测地形"};
            }
            value = -value;
            m_maximumDepth = std::max(m_maximumDepth, value);
        }
        return std::nullopt;
    }

    std::variant<PreparedSection, PreparationFailure> Configure(SolverParameters solver) const
    {
        const auto& request = m_parameters;
        if (m_elevation.range.size() < 2) {
            return PreparationFailure{PreparationCode::kDataError, "采样环境未覆盖传播箱体或海水边界"};
        }
        for (const auto sourceDepthM : m_parameters.sourceDepths) {
            if (const auto failure =
                    InputContract::CheckSource(sourceDepthM, m_elevation.elevation.front(), solver.verticalArray)) {
                return PreparationFailure{PreparationCode::kInvalidInput, failure->message};
            }
        }
        if (solver.settings.boxDepth == 0.0) {
            solver.settings.boxDepth = m_sound.depth.back() + 500.0;
        }
        if (!std::isfinite(solver.settings.boxDepth) || solver.settings.boxDepth <= 0.0 ||
            solver.settings.boxDepth > 100000.0) {
            return PreparationFailure{PreparationCode::kInvalidInput, "传播箱体深度不足或超出边界"};
        }
        const double ranges = std::floor(request.maxRange / request.rangeStep) + 1.0;
        const double depths = std::floor(m_maximumDepth / request.depthStep) + 1.0;
        if (!std::isfinite(ranges) || !std::isfinite(depths) || ranges > 65536.0 || depths > 65536.0 ||
            ranges * depths > static_cast<double>(kMaxAcousticCells) ||
            m_sound.depth.size() > kMaxAcousticCells / (m_sound.range.size() + 1)) {
            return PreparationFailure{PreparationCode::kCapacity, "接收或声速网格超出 2097152 点预算"};
        }
        PreparedSection result;
        if (m_tailFilled) {
            result.preparation.warnings.emplace_back("声速剖面缺测尾部已按最后有效声速填补");
        }
        if (solver.verticalArray.enabled && solver.settings.fieldMode != FieldMode::kCoherent) {
            result.preparation.warnings.emplace_back("垂直阵计算已采用相干声场");
        }
        if (solver.settings.soundSpeedInterpolation != SoundSpeedInterpolation::kQuadratic) {
            result.preparation.warnings.emplace_back("二维声速断面已采用原入口的二次插值");
        }
        if (m_hasCompleteSamples) {
            solver.settings.soundSpeedInterpolation = SoundSpeedInterpolation::kQuadratic;
            solver.settings.fieldMode = InputContract::EffectiveFieldMode(solver);
        }
        result.input.grid = {0.0, request.maxRange, static_cast<std::size_t>(ranges),
                             0.0, m_maximumDepth,   static_cast<std::size_t>(depths)};
        result.input.solver = std::move(solver);
        return result;
    }

    std::optional<PreparationFailure> Assemble(PreparedSection& result)
    {
        const auto& options = m_parameters;
        result.input.medium.bathymetry = {std::move(m_elevation.range), std::move(m_elevation.elevation)};
        result.input.medium.bottomRange = result.input.medium.bathymetry.range;
        if (options.bottomRange.empty() && options.bottomMaterials.size() == 1) {
            result.input.medium.bottomMaterials.assign(
                result.input.medium.bottomRange.size(), options.bottomMaterials.front()
            );
        } else if (options.bottomRange == result.input.medium.bottomRange &&
                   options.bottomMaterials.size() == options.bottomRange.size()) {
            result.input.medium.bottomMaterials = std::move(m_parameters.bottomMaterials);
        } else {
            return PreparationFailure{PreparationCode::kInvalidInput, "底质剖面必须与实际地形采样轴一一对应"};
        }
        // 原入口的 -20000 km 外推列；保持原点值复制、深度主序和后续列顺序。
        const auto originalColumns = m_sound.range.size();
        std::vector<double> values;
        values.reserve(m_sound.depth.size() * (originalColumns + 1));
        for (std::size_t depth = 0; depth < m_sound.depth.size(); ++depth) {
            const auto start = m_sound.speed.begin() + static_cast<std::ptrdiff_t>(depth * originalColumns);
            values.push_back(*start);
            values.insert(values.end(), start, start + static_cast<std::ptrdiff_t>(originalColumns));
        }
        m_sound.range.insert(m_sound.range.begin(), -20000000.0);
        m_sound.speed = std::move(values);
        result.input.medium.soundSpeed = {std::move(m_sound.range), std::move(m_sound.depth), std::move(m_sound.speed)};
        return std::nullopt;
    }

    environment::SoundSpeedSection m_sound;
    environment::ElevationSection m_elevation;
    SectionPreparationParameters m_parameters;
    PreparationRecord m_preparation;
    bool m_tailFilled = false;
    bool m_observationsApplied = false;
    bool m_hasCompleteSamples = false;
    std::vector<std::size_t> m_validSoundDepthCounts;
    std::vector<double> m_materialRange;
    std::array<std::size_t, 3> m_materialCounts{};
    double m_maximumDepth = 0.0;
};
}  // namespace

std::variant<PreparedSection, PreparationFailure> PrepareSection(
    environment::SoundSpeedSection sound, environment::ElevationSection elevation,
    SectionPreparationParameters parameters, PreparationRecord preparation
)
{
    return SectionPreparation(std::move(sound), std::move(elevation), std::move(parameters), std::move(preparation))
        .Run();
}

std::variant<PreparedSection, PreparationFailure> PrepareSection(
    environment::SoundSpeedSection sound, environment::BathymetrySection bathymetry,
    SectionPreparationParameters parameters, PreparationRecord preparation
)
{
    // 原生读取已按原规则转正水深；一次取负进入已验收的高程准备核，不重复 abs 或填补缺测。
    for (auto& waterDepth : bathymetry.waterDepth) {
        waterDepth = -waterDepth;
    }
    environment::ElevationSection elevation{std::move(bathymetry.range), std::move(bathymetry.waterDepth)};
    return PrepareSection(std::move(sound), std::move(elevation), std::move(parameters), std::move(preparation));
}

std::variant<PreparedSection, PreparationFailure> PrepareSection(
    environment::EnvironmentSection environment, SectionPreparationParameters parameters, PreparationRecord preparation
)
{
    return SectionPreparation(std::move(environment), std::move(parameters), std::move(preparation)).Run();
}
std::variant<PreparedSection, PreparationFailure> PrepareSource(
    PreparedSection prepared, double sourceDepth, VerticalArrayParameters sourceArray
)
{
    try {
        prepared.input.sourceDepth = RoundPhysicalValue(sourceDepth);
        sourceArray.elementSpacing = RoundPhysicalValue(sourceArray.elementSpacing);
        sourceArray.actual.steeringAngle = RoundPhysicalValue(sourceArray.actual.steeringAngle);
        // 原显式数组经 JSON 六位边界；隐式数组则在已量化的中心/间距上生成，不再舍入。
        RoundPhysicalValues(sourceArray.actual.elementDepths);
        prepared.input.solver.verticalArray = sourceArray;
        if (const auto failure = InputContract::CheckParameters(prepared.input.solver)) {
            return PreparationFailure{PreparationCode::kInvalidInput, failure->message};
        }
        if (sourceArray.enabled) {
            const auto count = sourceArray.actual.elementDepths.empty() ? sourceArray.elementCount
                                                                        : sourceArray.actual.elementDepths.size();
            std::vector<double> actualDepths;
            actualDepths.reserve(count);
            for (std::size_t index = 0; index < count; ++index) {
                actualDepths.push_back(InputContract::SourceElementDepth(prepared.input.sourceDepth, sourceArray, index)
                );
            }
            prepared.input.solver.verticalArray.actual.elementDepths = std::move(actualDepths);
        }
        prepared.input.solver.settings.fieldMode = InputContract::EffectiveFieldMode(prepared.input.solver);
        auto checked = InputContract::Check(prepared.input);
        if (const auto* failure = std::get_if<InputFailure>(&checked)) {
            return PreparationFailure{PreparationCode::kInvalidInput, failure->message};
        }
        prepared.effective = std::get<InputContract>(checked);
        return prepared;
    } catch (const std::invalid_argument& failure) {
        return PreparationFailure{PreparationCode::kInvalidInput, failure.what()};
    }
}

}  // namespace dcp::acoustic


#include "InputContract.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace dcp::acoustic {
namespace {
constexpr std::size_t kMaxCells = kMaxAcousticCells;
constexpr std::size_t kMaxRays = 100000;
constexpr std::size_t kMaxElements = 64;

void Require(bool condition, const char* message)
{
    if (!condition) {
        throw std::invalid_argument(message);
    }
}
void RequireAxis(const std::vector<double>& axis, std::size_t minimum)
{
    Require(axis.size() >= minimum && axis.size() <= kMaxCells, "环境轴长度无效或超出支持范围");
    for (std::size_t index = 0; index < axis.size(); ++index) {
        Require(std::isfinite(axis[index]), "环境坐标含非有限值");
        if (index != 0) {
            Require(axis[index] > axis[index - 1], "环境坐标必须严格递增");
        }
    }
}
void ValidateInput(const SectionInput& task)
{
    Require(
        std::isfinite(task.frequencyHz) && task.frequencyHz > 0.0 && task.frequencyHz <= 1000000.0 &&
            std::isfinite(task.sourceDepthM) && task.sourceDepthM > 0.0,
        "声源频率或深度无效"
    );
    const auto& grid = task.grid;
    Require(
        grid.rangeCount > 0 && grid.depthCount > 0 && grid.rangeCount <= kMaxCells &&
            grid.depthCount <= kMaxCells / grid.rangeCount,
        "接收网格为空或超过 2097152 点"
    );
    Require(
        std::isfinite(grid.startRangeM) && std::isfinite(grid.endRangeM) && grid.startRangeM >= 0.0 &&
            grid.endRangeM >= grid.startRangeM && grid.endRangeM <= 10000000.0 &&
            (grid.rangeCount == 1 || grid.endRangeM > grid.startRangeM) && std::isfinite(grid.startDepthM) &&
            std::isfinite(grid.endDepthM) && grid.startDepthM >= 0.0 && grid.endDepthM >= grid.startDepthM &&
            grid.endDepthM <= 100000.0 && (grid.depthCount == 1 || grid.endDepthM > grid.startDepthM),
        "接收网格坐标无效"
    );
    const auto& solver = task.solver;
    if (const auto failure = InputContract::CheckParameters(solver)) {
        throw std::invalid_argument(failure->message);
    }
    Require(
        solver.rayCount >= 2 && solver.rayCount <= kMaxRays && std::isfinite(solver.minLaunchAngleDeg) &&
            std::isfinite(solver.maxLaunchAngleDeg) && solver.minLaunchAngleDeg >= -180.0 &&
            solver.maxLaunchAngleDeg <= 180.0 && solver.maxLaunchAngleDeg > solver.minLaunchAngleDeg &&
            std::isfinite(solver.stepM) && solver.stepM >= 0.0 && std::isfinite(solver.boxRangeM) &&
            solver.boxRangeM > grid.endRangeM && solver.boxRangeM <= 10000000.0 && std::isfinite(solver.boxDepthM) &&
            solver.boxDepthM > grid.endDepthM && solver.boxDepthM <= 100000.0,
        "射线、步长或计算箱体参数无效"
    );
    const auto& environment = task.medium;
    const auto& sound = environment.soundSpeed;
    RequireAxis(sound.depthM, 2);
    if (!sound.rangeM.empty()) {
        RequireAxis(sound.rangeM, 2);
        Require(sound.rangeM.front() <= 0.0 && sound.rangeM.back() >= solver.boxRangeM, "二维声速轴未覆盖传播箱体");
    }
    Require(
        !sound.rangeM.empty() || solver.soundSpeedInterpolation != SoundSpeedInterpolation::kQuadratic,
        "二维插值要求距离声速矩阵"
    );
    const auto columns = std::max<std::size_t>(1, sound.rangeM.size());
    Require(
        columns <= kMaxCells / sound.depthM.size() && sound.speedMps.size() == sound.depthM.size() * columns,
        "声速矩阵与独立坐标轴不一致或超出容量"
    );
    for (const auto value : sound.speedMps) {
        Require(std::isfinite(value) && value > 0.0 && value <= 20000.0, "声速矩阵含无效值");
    }
    const auto& bathymetry = environment.bathymetry;
    if (bathymetry.rangeM.empty()) {
        Require(bathymetry.waterDepthM.size() == 1, "常量水深必须只有一个深度值");
    } else {
        RequireAxis(bathymetry.rangeM, 2);
        Require(
            bathymetry.waterDepthM.size() == bathymetry.rangeM.size() && bathymetry.rangeM.front() <= 0.0 &&
                bathymetry.rangeM.back() >= grid.endRangeM,
            "地形剖面维度或覆盖范围无效"
        );
    }
    for (const auto value : bathymetry.waterDepthM) {
        Require(std::isfinite(value) && value > 0.0 && value <= 100000.0, "地形剖面必须为正海水深度");
    }
    Require(
        sound.depthM.front() <= 0.0 &&
            sound.depthM.back() >= *std::max_element(bathymetry.waterDepthM.begin(), bathymetry.waterDepthM.end()),
        "声速深度轴未覆盖海水边界"
    );
    Require(!environment.bottomMaterials.empty(), "必须显式提供底质，不能使用隐式默认值");
    if (environment.bottomRangeM.empty()) {
        Require(environment.bottomMaterials.size() == 1, "常量底质只能有一组材料参数");
    } else {
        RequireAxis(environment.bottomRangeM, 2);
        Require(
            environment.bottomRangeM == bathymetry.rangeM &&
                environment.bottomMaterials.size() == environment.bottomRangeM.size(),
            "首期底质剖面须与地形采样轴一一对应"
        );
    }
    for (const auto& material : environment.bottomMaterials) {
        Require(InputContract::IsValidMaterial(material), "显式半空间底质参数无效");
    }
    if (const auto failure = InputContract::CheckSource(
            task.sourceDepthM,
            [&]() {
                if (bathymetry.rangeM.empty()) {
                    return bathymetry.waterDepthM.front();
                }
                const auto found = std::lower_bound(bathymetry.rangeM.begin(), bathymetry.rangeM.end(), 0.0);
                const auto index = static_cast<std::size_t>(found - bathymetry.rangeM.begin());
                if (*found == 0.0) {
                    return bathymetry.waterDepthM[index];
                }
                const double fraction =
                    -bathymetry.rangeM[index - 1] / (bathymetry.rangeM[index] - bathymetry.rangeM[index - 1]);
                return bathymetry.waterDepthM[index - 1] +
                       fraction * (bathymetry.waterDepthM[index] - bathymetry.waterDepthM[index - 1]);
            }(),
            solver.verticalArray
        )) {
        throw std::invalid_argument(failure->message);
    }
}

std::size_t Add(std::size_t first, std::size_t second)
{
    Require(second <= std::numeric_limits<std::size_t>::max() - first, "声场内存预留加法溢出");
    return first + second;
}
std::size_t Multiply(std::size_t count, std::size_t bytes)
{
    Require(bytes == 0 || count <= std::numeric_limits<std::size_t>::max() / bytes, "声场内存预留乘法溢出");
    return count * bytes;
}
bool ValidAxis(double start, double end, std::size_t count)
{
    return count > 0 && count <= kMaxAcousticCells && std::isfinite(start) && std::isfinite(end) && end >= start &&
           (count == 1 || end > start);
}
double AxisValue(double start, double end, std::size_t count, std::size_t index)
{
    if (count == 1) {
        return start;
    }
    if (index + 1 == count) {
        return end;
    }
    const double step = (end - start) / static_cast<double>(count - 1);
    return start + static_cast<double>(index) * step;
}
}  // namespace

FieldMode InputContract::EffectiveFieldMode(const SolverParameters& parameters) noexcept
{
    return parameters.verticalArray.enabled ? FieldMode::kCoherent : parameters.fieldMode;
}
std::optional<InputFailure> InputContract::CheckParameters(const SolverParameters& solver)
{
    const auto& array = solver.verticalArray;
    if (static_cast<unsigned>(solver.fieldMode) > 2 || static_cast<unsigned>(solver.beamType) > 6 ||
        static_cast<unsigned>(solver.beamWidth) > 4 || static_cast<unsigned>(solver.beamCurvature) > 2 ||
        static_cast<unsigned>(solver.soundSpeedInterpolation) > 4 ||
        static_cast<unsigned>(solver.surfaceBoundary) > 1 || static_cast<unsigned>(solver.bottomBoundary) > 2 ||
        static_cast<unsigned>(solver.absorptionModel) > 2 || solver.rayCount < 2 || solver.rayCount > kMaxRays ||
        !std::isfinite(solver.minLaunchAngleDeg) || !std::isfinite(solver.maxLaunchAngleDeg) ||
        solver.minLaunchAngleDeg < -180.0 || solver.maxLaunchAngleDeg > 180.0 ||
        solver.minLaunchAngleDeg >= solver.maxLaunchAngleDeg || !std::isfinite(solver.stepM) || solver.stepM < 0.0 ||
        !std::isfinite(solver.boxRangeM) || solver.boxRangeM < 0.0 || !std::isfinite(solver.boxDepthM) ||
        solver.boxDepthM < 0.0 || !std::isfinite(array.elementSpacingM) || array.elementSpacingM <= 0.0 ||
        !std::isfinite(array.steeringAngleDeg) || (array.phaseSign != -1 && array.phaseSign != 1) ||
        array.elementCount > kMaxElements || array.elementDepthsM.size() > kMaxElements ||
        (array.enabled && array.elementCount == 0 && array.elementDepthsM.empty()) ||
        !std::all_of(array.elementDepthsM.begin(), array.elementDepthsM.end(), [](double depth) {
            return std::isfinite(depth) && depth > 0.0 && depth <= 100000.0;
        })) {
        return InputFailure{"求解枚举、射线、角度、箱体或垂直阵参数无效"};
    }
    if (solver.beamType == BeamType::kCervenyRayCentered ||
        (solver.beamType == BeamType::kCervenyCartesian &&
         (solver.beamWidth == BeamWidth::kNone || solver.beamWidth == BeamWidth::kCerveny))) {
        return InputFailure{"原 TL 核心尚未实现所选 Cerveny 组合"};
    }
    return std::nullopt;
}
bool InputContract::IsValidMaterial(const BottomMaterial& material)
{
    return std::isfinite(material.compressionalSpeedMps) && material.compressionalSpeedMps > 0.0 &&
           material.compressionalSpeedMps <= 20000.0 && std::isfinite(material.shearSpeedMps) &&
           material.shearSpeedMps >= 0.0 && material.shearSpeedMps <= 20000.0 &&
           std::isfinite(material.densityGPerCm3) && material.densityGPerCm3 > 0.0 &&
           material.densityGPerCm3 <= 100.0 && std::isfinite(material.compressionalAttenuationDbPerWavelength) &&
           material.compressionalAttenuationDbPerWavelength >= 0.0 &&
           std::isfinite(material.shearAttenuationDbPerWavelength) && material.shearAttenuationDbPerWavelength >= 0.0;
}
std::optional<InputFailure> InputContract::CheckSource(
    double depthM, double waterDepthM, const VerticalArrayParameters& array
)
{
    try {
        Require(std::isfinite(depthM) && depthM > 0.0 && depthM < waterDepthM, "声源落在海面或海底之外");
        Require(
            array.elementCount <= kMaxElements && array.elementDepthsM.size() <= kMaxElements &&
                std::isfinite(array.elementSpacingM) && array.elementSpacingM > 0.0 &&
                std::isfinite(array.steeringAngleDeg) && (array.phaseSign == -1 || array.phaseSign == 1),
            "垂直阵配置含无效标量或超限"
        );
        for (const auto depth : array.elementDepthsM) {
            Require(std::isfinite(depth), "垂直阵显式深度含非有限值");
        }
        if (array.enabled) {
            const auto count = array.elementDepthsM.empty() ? array.elementCount : array.elementDepthsM.size();
            Require(
                count >= 1 && count <= kMaxElements && std::isfinite(array.elementSpacingM) &&
                    array.elementSpacingM > 0.0 && std::isfinite(array.steeringAngleDeg) &&
                    (array.phaseSign == -1 || array.phaseSign == 1),
                "垂直阵参数无效"
            );
            for (std::size_t index = 0; index < count; ++index) {
                const auto depth = array.elementDepthsM.empty()
                                       ? depthM + (static_cast<double>(index) - 0.5 * static_cast<double>(count - 1)) *
                                                      array.elementSpacingM
                                       : array.elementDepthsM[index];
                Require(std::isfinite(depth) && depth > 0.0 && depth < waterDepthM, "垂直阵阵元落在海面或海底之外");
            }
        }
        return std::nullopt;
    } catch (const std::invalid_argument& failure) {
        return InputFailure{failure.what()};
    }
}
std::vector<double> InputContract::Axis(double start, double end, std::size_t count)
{
    Require(ValidAxis(start, end, count), "实际坐标轴参数无效");
    std::vector<double> axis(count);
    for (std::size_t index = 0; index < count; ++index) {
        axis[index] = AxisValue(start, end, count, index);
    }
    return axis;
}
bool InputContract::MatchesAxis(const std::vector<double>& axis, double start, double end, std::size_t count)
{
    if (axis.size() != count || !ValidAxis(start, end, count)) {
        return false;
    }
    for (std::size_t index = 0; index < count; ++index) {
        if (axis[index] != AxisValue(start, end, count, index)) {
            return false;
        }
    }
    return true;
}
namespace {
InputContract NormalizeParameters(const SolverParameters& requested, const ReceiverGrid& grid, bool twoDimensionalSound)
{
    InputContract effective;
    effective.fieldMode = InputContract::EffectiveFieldMode(requested);
    effective.soundSpeedInterpolation = requested.soundSpeedInterpolation;
    effective.boxRangeM = static_cast<float>(requested.boxRangeM / 1000.0) * 1000.0;
    effective.boxDepthM = static_cast<float>(requested.boxDepthM);
    effective.stepM = static_cast<float>(requested.stepM);
    effective.minLaunchAngleDeg = static_cast<float>(requested.minLaunchAngleDeg);
    effective.maxLaunchAngleDeg = static_cast<float>(requested.maxLaunchAngleDeg);
    effective.automaticStep = std::abs(effective.stepM) < 1e-6;
    if (effective.automaticStep) {
        const double lastDepth = grid.depthCount == 1 ? grid.startDepthM : grid.endDepthM;
        effective.stepM = lastDepth / 10.0f;
        Require(effective.stepM > 0.0, "自动步长要求接收深度终点大于海面");
    }
    if (twoDimensionalSound) {
        effective.soundSpeedInterpolation = SoundSpeedInterpolation::kQuadratic;
    }
    Require(
        std::isfinite(effective.stepM) && effective.stepM > 0.0 && std::isfinite(static_cast<float>(effective.stepM)) &&
            effective.maxLaunchAngleDeg > effective.minLaunchAngleDeg && effective.boxRangeM > grid.endRangeM &&
            effective.boxDepthM > grid.endDepthM,
        "原核浮点量化后步长、发射角或传播箱体不再有效"
    );
    return effective;
}
}  // namespace

void InputContract::ApplyTo(SolverParameters& parameters) const noexcept
{
    parameters.fieldMode = fieldMode;
    parameters.boxRangeM = boxRangeM;
    parameters.boxDepthM = boxDepthM;
    parameters.stepM = stepM;
    parameters.minLaunchAngleDeg = minLaunchAngleDeg;
    parameters.maxLaunchAngleDeg = maxLaunchAngleDeg;
    parameters.soundSpeedInterpolation = soundSpeedInterpolation;
}
std::optional<std::size_t> InputContract::ResultBytes(const ReceiverGrid& grid)
{
    if (grid.rangeCount == 0 || grid.depthCount == 0 || grid.rangeCount > kMaxAcousticCells ||
        grid.depthCount > kMaxAcousticCells / grid.rangeCount) {
        return std::nullopt;
    }
    try {
        return Multiply(
            Add(Multiply(grid.rangeCount, grid.depthCount), Add(grid.rangeCount, grid.depthCount)), sizeof(double)
        );
    } catch (const std::invalid_argument&) {
        return std::nullopt;
    }
}
std::variant<InputContract, InputFailure> InputContract::Check(const SectionInput& input)
{
    try {
        ValidateInput(input);
        return NormalizeParameters(input.solver, input.grid, !input.medium.soundSpeed.rangeM.empty());
    } catch (const std::invalid_argument& failure) {
        return InputFailure{failure.what()};
    }
}
}  // namespace dcp::acoustic

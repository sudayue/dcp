#include "FastAcousticInput.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

#include "Engine/Attenuation.h"
#include "Engine/Boundary.h"
#include "Engine/Interpolation.h"
#include "Engine/SoundSpeed.h"
#include "Engine/VerticalArray.h"
#include "FastAcousticInputState.h"

namespace dcp::acoustic {
namespace {
constexpr std::size_t kMaxCells = 2 * 1024 * 1024;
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
void RequireMaterial(const environment::BottomMaterial& material)
{
    Require(std::isfinite(material.compressionalSpeedMps) && material.compressionalSpeedMps > 0.0 &&
                material.compressionalSpeedMps <= 20000.0 && std::isfinite(material.shearSpeedMps) &&
                material.shearSpeedMps >= 0.0 && material.shearSpeedMps <= 20000.0 &&
                std::isfinite(material.densityGPerCm3) && material.densityGPerCm3 > 0.0 &&
                material.densityGPerCm3 <= 100.0 && std::isfinite(material.compressionalAttenuationDbPerWavelength) &&
                material.compressionalAttenuationDbPerWavelength >= 0.0 &&
                std::isfinite(material.shearAttenuationDbPerWavelength) &&
                material.shearAttenuationDbPerWavelength >= 0.0,
            "显式半空间底质参数无效");
}
void ValidateTask(const SectionTask& task)
{
    Require(!task.calculationId.empty() && task.calculationId.size() <= 128 && !task.taskId.empty() &&
                task.taskId.size() <= 128,
            "计算和断面标识必须非空且不超过 128 字节");
    Require(std::isfinite(task.frequencyHz) && task.frequencyHz > 0.0 && task.frequencyHz <= 1000000.0 &&
                std::isfinite(task.bearingDeg) && std::isfinite(task.sourceDepthM) && task.sourceDepthM > 0.0,
            "声源频率、方位或深度无效");
    const auto& grid = task.grid;
    Require(grid.rangeCount > 0 && grid.depthCount > 0 && grid.rangeCount <= kMaxCells &&
                grid.depthCount <= kMaxCells / grid.rangeCount,
            "接收网格为空或超过 2097152 点");
    Require(std::isfinite(grid.startRangeM) && std::isfinite(grid.endRangeM) && grid.startRangeM >= 0.0 &&
                grid.endRangeM >= grid.startRangeM && grid.endRangeM <= 10000000.0 &&
                (grid.rangeCount == 1 || grid.endRangeM > grid.startRangeM) && std::isfinite(grid.startDepthM) &&
                std::isfinite(grid.endDepthM) && grid.startDepthM >= 0.0 && grid.endDepthM >= grid.startDepthM &&
                grid.endDepthM <= 100000.0 && (grid.depthCount == 1 || grid.endDepthM > grid.startDepthM),
            "接收网格坐标无效");
    const auto& solver = task.solver;
    Require(solver.rayCount >= 2 && solver.rayCount <= kMaxRays && std::isfinite(solver.minLaunchAngleDeg) &&
                std::isfinite(solver.maxLaunchAngleDeg) && solver.minLaunchAngleDeg >= -180.0 &&
                solver.maxLaunchAngleDeg <= 180.0 && solver.maxLaunchAngleDeg > solver.minLaunchAngleDeg &&
                std::isfinite(solver.stepM) && solver.stepM >= 0.0 && std::isfinite(solver.boxRangeM) &&
                solver.boxRangeM > grid.endRangeM && solver.boxRangeM <= 10000000.0 &&
                std::isfinite(solver.boxDepthM) && solver.boxDepthM > grid.endDepthM && solver.boxDepthM <= 100000.0,
            "射线、步长或计算箱体参数无效");
    const auto& environment = task.environment;
    const auto& sound = environment.soundSpeed;
    RequireAxis(sound.depthM, 2);
    if (!sound.rangeM.empty()) {
        RequireAxis(sound.rangeM, 2);
        Require(sound.rangeM.front() <= 0.0 && sound.rangeM.back() >= solver.boxRangeM, "二维声速轴未覆盖传播箱体");
    }
    Require(!sound.rangeM.empty() || solver.soundSpeedInterpolation != SoundSpeedInterpolation::kQuadratic,
            "二维插值要求距离声速矩阵");
    const auto columns = std::max<std::size_t>(1, sound.rangeM.size());
    Require(columns <= kMaxCells / sound.depthM.size() && sound.speedMps.size() == sound.depthM.size() * columns,
            "声速矩阵与独立坐标轴不一致或超出容量");
    for (const auto value : sound.speedMps) {
        Require(std::isfinite(value) && value > 0.0 && value <= 20000.0, "声速矩阵含无效值");
    }
    const auto& bathymetry = environment.bathymetry;
    if (bathymetry.rangeM.empty()) {
        Require(bathymetry.waterDepthM.size() == 1, "常量水深必须只有一个深度值");
    } else {
        RequireAxis(bathymetry.rangeM, 2);
        Require(bathymetry.waterDepthM.size() == bathymetry.rangeM.size() && bathymetry.rangeM.front() <= 0.0 &&
                    bathymetry.rangeM.back() >= grid.endRangeM,
                "地形剖面维度或覆盖范围无效");
    }
    for (const auto value : bathymetry.waterDepthM) {
        Require(std::isfinite(value) && value > 0.0 && value <= 100000.0, "地形剖面必须为正海水深度");
    }
    Require(sound.depthM.front() <= 0.0 &&
                sound.depthM.back() >= *std::max_element(bathymetry.waterDepthM.begin(), bathymetry.waterDepthM.end()),
            "声速深度轴未覆盖海水边界");
    Require(task.sourceDepthM < bathymetry.waterDepthM.front(), "声源落在海底或海底以下");
    Require(!environment.bottomMaterials.empty(), "必须显式提供底质，不能使用隐式默认值");
    if (environment.bottomRangeM.empty()) {
        Require(environment.bottomMaterials.size() == 1, "常量底质只能有一组材料参数");
    } else {
        RequireAxis(environment.bottomRangeM, 2);
        Require(environment.bottomRangeM == bathymetry.rangeM &&
                    environment.bottomMaterials.size() == environment.bottomRangeM.size(),
                "首期底质剖面须与地形采样轴一一对应");
    }
    for (const auto& material : environment.bottomMaterials) {
        RequireMaterial(material);
    }
    const auto& array = solver.verticalArray;
    if (array.enabled) {
        const auto count = array.elementDepthsM.empty() ? array.elementCount : array.elementDepthsM.size();
        Require(count >= 1 && count <= kMaxElements && std::isfinite(array.elementSpacingM) &&
                    array.elementSpacingM > 0.0 && std::isfinite(array.steeringAngleDeg) &&
                    (array.phaseSign == -1 || array.phaseSign == 1),
                "垂直阵参数无效");
        for (std::size_t index = 0; index < count; ++index) {
            const auto depth =
                array.elementDepthsM.empty()
                    ? task.sourceDepthM +
                          (static_cast<double>(index) - 0.5 * static_cast<double>(count - 1)) * array.elementSpacingM
                    : array.elementDepthsM[index];
            Require(std::isfinite(depth) && depth > 0.0 && depth < bathymetry.waterDepthM.front(),
                    "垂直阵阵元落在海面或海底之外");
        }
    }
}

template <class TEnum, class TValue, std::size_t Size>
TValue MapEnum(TEnum value, const std::array<TValue, Size>& choices)
{
    const auto index = static_cast<std::size_t>(value);
    Require(index < Size, "声场选项枚举值无效");
    return choices[index];
}
engine::VectorXd ToEigen(const std::vector<double>& values)
{
    return Eigen::Map<const Eigen::VectorXd>(values.data(), static_cast<Eigen::Index>(values.size()));
}
void SetHalfSpace(engine::HSInfo& halfSpace, const environment::BottomMaterial& material, double depth)
{
    halfSpace.depth = depth;
    halfSpace.alphaR = material.compressionalSpeedMps;
    halfSpace.alphaI = material.compressionalAttenuationDbPerWavelength;
    halfSpace.betaR = material.shearSpeedMps;
    halfSpace.betaI = material.shearAttenuationDbPerWavelength;
    halfSpace.rho = material.densityGPerCm3;
    halfSpace.bc = engine::BoundaryCondition::kHalfSpace;
}
engine::HSInfo2 MaterialAt(const environment::BottomMaterial& material, double depth, engine::EngineParameters& params)
{
    engine::HSInfo2 output{};
    output.depth = depth;
    output.alphaR = material.compressionalSpeedMps;
    output.alphaI = material.compressionalAttenuationDbPerWavelength;
    output.betaR = material.shearSpeedMps;
    output.betaI = material.shearAttenuationDbPerWavelength;
    output.rho = material.densityGPerCm3;
    output.cP = engine::ComplexSoundSpeed(output.alphaR, output.alphaI, params.freqinfo->freq, params.attenUnit);
    output.cS = engine::ComplexSoundSpeed(output.betaR, output.betaI, params.freqinfo->freq, params.attenUnit);
    return output;
}
void SetBoundary(engine::EngineParameters& params, const EnvironmentSection& environment,
                 const SolverParameters& solver)
{
    params.attenUnit = MapEnum(solver.absorptionModel, std::array{engine::AttenuationMode::kDbPerWavelength,
                                                                  engine::AttenuationMode::kDbPerLambdaThorpe,
                                                                  engine::AttenuationMode::kDbPerLambdaFrancGarr});
    params.ft = 1000.0;
    params.bdry->top.hs.depth = 0.0;
    auto& bottom = params.bdry->bot.hs;
    SetHalfSpace(bottom, environment.bottomMaterials.front(), environment.bathymetry.waterDepthM.back());
    bottom.cP = engine::ComplexSoundSpeed(bottom.alphaR, bottom.alphaI, params.freqinfo->freq, params.attenUnit);
    bottom.cS = engine::ComplexSoundSpeed(bottom.betaR, bottom.betaI, params.freqinfo->freq, params.attenUnit);
    params.natiPts = 2;
    params.top.resize(1, 2);
    params.top(0).x = engine::Vector2d(-engine::kInfiniteRange, 0.0);
    params.top(1).x = engine::Vector2d(engine::kInfiniteRange, 0.0);
    params.atiType = engine::BoundaryShapeMode::kNone;
    const auto& bathymetry = environment.bathymetry;
    if (bathymetry.rangeM.empty()) {
        params.nbtyPts = 2;
        params.bot.resize(1, 2);
        params.bot(0).x = engine::Vector2d(-engine::kInfiniteRange, bottom.depth);
        params.bot(1).x = engine::Vector2d(engine::kInfiniteRange, bottom.depth);
        params.btyType = engine::BoundaryShapeMode::kNone;
    } else {
        const auto count = bathymetry.rangeM.size();
        params.nbtyPts = static_cast<int>(count + 2);
        params.bot.resize(1, params.nbtyPts);
        for (std::size_t index = 0; index < count; ++index) {
            auto& point = params.bot(static_cast<Eigen::Index>(index + 1));
            point.x = engine::Vector2d(bathymetry.rangeM[index], bathymetry.waterDepthM[index]);
            const auto& material = environment.bottomRangeM.empty() ? environment.bottomMaterials.front()
                                                                    : environment.bottomMaterials[index];
            point.hs = MaterialAt(material, bathymetry.waterDepthM[index], params);
        }
        params.bot(0) = params.bot(1);
        params.bot(0).x.x() = -engine::kInfiniteRange;
        params.bot(params.nbtyPts - 1) = params.bot(params.nbtyPts - 2);
        params.bot(params.nbtyPts - 1).x.x() = engine::kInfiniteRange;
        params.btyType = environment.bottomRangeM.empty() ? engine::BoundaryShapeMode::kLinearShort
                                                          : engine::BoundaryShapeMode::kLinearLong;
    }
    engine::ComputeBdryTangentNormal(params);
}
}  // namespace

FastAcousticInput::FastAcousticInput(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}
FastAcousticInput::~FastAcousticInput() = default;
FastAcousticInput::FastAcousticInput(FastAcousticInput&&) noexcept = default;
FastAcousticInput& FastAcousticInput::operator=(FastAcousticInput&&) noexcept = default;

std::variant<FastAcousticInput, SolverFailure> FastAcousticInput::Prepare(const SectionTask& task,
                                                                          std::size_t maxWorkBytes)
{
    try {
        ValidateTask(task);
        const auto& soundInput = task.environment.soundSpeed;
        // 覆盖声速两份二维矩阵、插值系数及预处理临时量、边界点、坐标和角度。
        const std::size_t reservedInputBytes =
            soundInput.speedMps.size() * 2 * sizeof(double) + soundInput.depthM.size() * 288 +
            task.environment.bathymetry.waterDepthM.size() * 256 + task.solver.rayCount * sizeof(double) +
            (task.grid.rangeCount + task.grid.depthCount) * 2 * sizeof(double) + 65536;
        if (reservedInputBytes > maxWorkBytes) {
            return SolverFailure{SolverFailureCode::kCapacityExceeded, "声速预处理与参数对象超过求解工作内存预算"};
        }
        auto impl = std::make_unique<Impl>();
        impl->reservedInputBytes = reservedInputBytes;
        auto& params = impl->parameters;
        auto& result = impl->result;
        result.calculationId = task.calculationId;
        result.taskId = task.taskId;
        result.sectionIndex = task.sectionIndex;
        result.sourceRole = task.sourceRole;
        result.bearingDeg = task.bearingDeg;
        result.frequencyHz = task.frequencyHz;
        result.sourceDepthM = task.sourceDepthM;
        result.effectiveParameters = task.solver;
        result.provenance = task.environment.provenance;
        result.preparationRule = task.environment.preparationRule;
        result.warnings = task.environment.warnings;
        impl->frequency.freq = task.frequencyHz;
        impl->frequency.nfreq = 1;
        using BeamKind = engine::BeamOptions::BeamKind;
        using Width = engine::BeamOptions::BeamWidthKind;
        using Curvature = engine::BeamOptions::BeamCurvatureKind;
        using Run = engine::RunMode;
        using Ssp = engine::SspMode;
        auto& beam = impl->beam;
        beam.beamType.SetBeamType(
            MapEnum(task.solver.beamType,
                    std::array{BeamKind::kGeometricCartesian, BeamKind::kGeometricRayCentered,
                               BeamKind::kGaussianCartesian, BeamKind::kGaussianRayCentered, BeamKind::kGaussianSimple,
                               BeamKind::kCervenyCartesian, BeamKind::kCervenyRayCentered}));
        beam.beamType.SetBeamWidthType(
            MapEnum(task.solver.beamWidth,
                    std::array{Width::kMinimum, Width::kSpaceFilling, Width::kWKB, Width::kCerveny, Width::kNone}));
        beam.beamType.SetBeamCurvatureType(
            MapEnum(task.solver.beamCurvature, std::array{Curvature::kSingle, Curvature::kDouble, Curvature::kZero}));
        beam.beamType.SetBeamShiftType(task.solver.beamShift ? engine::BeamOptions::BeamShiftKind::kShift
                                                             : engine::BeamOptions::BeamShiftKind::kNone);
        beam.runType = MapEnum(task.solver.fieldMode, std::array{Run::kIncoherent, Run::kCoherent, Run::kSemiCoherent});
        beam.sourceType = engine::SourceMode::kPoint;
        beam.gridType = engine::GridMode::kRectangular;
        // 原 JSON 入口 box/deltas 使用 float；保留这一有效参数量化。
        beam.box.r = static_cast<float>(task.solver.boxRangeM / 1000.0) * 1000.0;
        beam.box.z = static_cast<float>(task.solver.boxDepthM);
        beam.deltas = static_cast<float>(task.solver.stepM);
        beam.epsMultiplier = 1.0f;
        beam.rLoop = 100.0f;
        beam.nimage = 3;
        beam.iBeamWindow = 5;
        beam.component = ' ';
        auto& pos = impl->positions;
        pos.nSx = 1;
        pos.nSy = 1;
        pos.nRr = static_cast<int>(task.grid.rangeCount);
        pos.nRz = static_cast<int>(task.grid.depthCount);
        pos.nRzPerRange = pos.nRz;
        engine::Linspace(task.grid.startRangeM, task.grid.endRangeM, pos.nRr, pos.rr);
        engine::Linspace(task.grid.startDepthM, task.grid.endDepthM, pos.nRz, pos.rz);
        if (pos.nRr >= 2) {
            pos.deltaR = pos.rr[pos.nRr - 1] - pos.rr[pos.nRr - 2];
        }
        auto& array = params.txVerticalArray;
        array.enable = task.solver.verticalArray.enabled;
        array.centerDepth = task.sourceDepthM;
        array.elementSpacing = task.solver.verticalArray.elementSpacingM;
        array.elementCount = static_cast<int>(task.solver.verticalArray.elementCount);
        array.elementDepths = task.solver.verticalArray.elementDepthsM;
        array.steerAngleDeg = task.solver.verticalArray.steeringAngleDeg;
        array.normalizePower = task.solver.verticalArray.normalizePower;
        array.phaseSign = task.solver.verticalArray.phaseSign;
        if (array.enable) {
            pos.sz = ToEigen(engine::BuildTxArrayDepths(array));
        } else {
            pos.sz = engine::VectorXd::Constant(1, task.sourceDepthM);
        }
        pos.nSz = static_cast<int>(pos.sz.size());
        auto& angles = impl->angles;
        angles.nalpha = static_cast<int>(task.solver.rayCount);
        engine::Linspace(static_cast<float>(task.solver.minLaunchAngleDeg),
                         static_cast<float>(task.solver.maxLaunchAngleDeg), angles.nalpha, angles.alpha);
        for (Eigen::Index index = 0; index < angles.alpha.size(); ++index) {
            angles.alpha[index] *= engine::kDegRad;
        }
        angles.dalpha = (angles.alpha[angles.nalpha - 1] - angles.alpha[0]) / (angles.nalpha - 1);
        auto& sound = impl->soundSpeed;
        const auto& environmentSound = task.environment.soundSpeed;
        sound.z = ToEigen(environmentSound.depthM);
        sound.nPts = static_cast<int>(sound.z.size());
        sound.nz = sound.nPts;
        sound.rho = engine::VectorXd::Ones(sound.nPts);
        sound.alphaI = engine::VectorXd::Zero(sound.nPts);
        sound.betaR = engine::VectorXd::Zero(sound.nPts);
        sound.betaI = engine::VectorXd::Zero(sound.nPts);
        sound.attenUnit =
            MapEnum(task.solver.absorptionModel,
                    std::array{engine::AttenuationMode::kDbPerWavelength, engine::AttenuationMode::kDbPerLambdaThorpe,
                               engine::AttenuationMode::kDbPerLambdaFrancGarr});
        sound.type = MapEnum(task.solver.soundSpeedInterpolation,
                             std::array{Ssp::kLinear, Ssp::kN2Linear, Ssp::kPchip, Ssp::kCubic, Ssp::kQuad});
        if (environmentSound.rangeM.empty()) {
            sound.nr = 1;
            sound.alphaR = ToEigen(environmentSound.speedMps);
        } else {
            sound.type = engine::SspMode::kQuad;
            result.effectiveParameters.soundSpeedInterpolation = SoundSpeedInterpolation::kQuadratic;
            sound.is2D = true;
            sound.nr = static_cast<int>(environmentSound.rangeM.size());
            sound.seg.r = ToEigen(environmentSound.rangeM);
            sound.cMat.resize(sound.nPts, sound.nr);
            for (int depthIndex = 0; depthIndex < sound.nPts; ++depthIndex) {
                for (int rangeIndex = 0; rangeIndex < sound.nr; ++rangeIndex) {
                    sound.cMat(depthIndex, rangeIndex) =
                        environmentSound.speedMps[static_cast<std::size_t>(depthIndex) * sound.nr + rangeIndex];
                }
            }
            sound.alphaR = sound.cMat.col(0);
        }
        SetBoundary(params, task.environment, task.solver);
        params.bdry->bot.hs.bc = MapEnum(task.solver.bottomBoundary, std::array{engine::BoundaryCondition::kHalfSpace,
                                                                                engine::BoundaryCondition::kVacuum,
                                                                                engine::BoundaryCondition::kRigid});
        params.bdry->top.hs.bc = MapEnum(task.solver.surfaceBoundary, std::array{engine::BoundaryCondition::kVacuum,
                                                                                 engine::BoundaryCondition::kRigid});
        if (std::abs(beam.deltas) < 1e-6) {
            beam.deltas = (pos.rz[pos.nRz - 1] - params.bdry->top.hs.depth) / 10.0f;
            Require(beam.deltas > 0.0, "自动步长要求接收深度终点大于海面");
            beam.autoDeltas = true;
        }
        engine::PrepareSoundSpeed(params);
        auto& pattern = impl->sourcePattern;
        pattern.nsbpPts = 2;
        pattern.theta.resize(2);
        pattern.pat.resize(2);
        pattern.theta << -180.0, 180.0;
        pattern.pat << 1.0, 1.0;
        result.effectiveParameters.stepM = beam.deltas;
        result.effectiveParameters.boxRangeM = beam.box.r;
        result.effectiveParameters.boxDepthM = beam.box.z;
        result.effectiveParameters.minLaunchAngleDeg = static_cast<float>(task.solver.minLaunchAngleDeg);
        result.effectiveParameters.maxLaunchAngleDeg = static_cast<float>(task.solver.maxLaunchAngleDeg);
        return FastAcousticInput(std::move(impl));
    } catch (const std::invalid_argument& failure) {
        return SolverFailure{SolverFailureCode::kInvalidInput, failure.what()};
    } catch (const std::runtime_error& failure) {
        return SolverFailure{SolverFailureCode::kNumericalError, failure.what()};
    }
}
}  // namespace dcp::acoustic

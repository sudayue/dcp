#include "SectionSolve.h"

// 输入转换只消费本次已验证合同，所有原核存储由所属求解对象拥有。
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

namespace dcp::acoustic {
namespace {
// 业务枚举与原核枚举独立维护；配对表不依赖声明顺序或底层编号。
constexpr std::array kAbsorptionModes{
    std::pair{AbsorptionModel::kNone, engine::AttenuationMode::kDbPerWavelength},
    std::pair{AbsorptionModel::kThorp, engine::AttenuationMode::kDbPerLambdaThorpe},
    std::pair{AbsorptionModel::kFrancoisGarrison, engine::AttenuationMode::kDbPerLambdaFrancGarr}
};
constexpr std::array kBeamTypes{
    std::pair{BeamType::kGeometricCartesian, engine::BeamOptions::BeamKind::kGeometricCartesian},
    std::pair{BeamType::kGeometricRayCentered, engine::BeamOptions::BeamKind::kGeometricRayCentered},
    std::pair{BeamType::kGaussianCartesian, engine::BeamOptions::BeamKind::kGaussianCartesian},
    std::pair{BeamType::kGaussianRayCentered, engine::BeamOptions::BeamKind::kGaussianRayCentered},
    std::pair{BeamType::kGaussianSimple, engine::BeamOptions::BeamKind::kGaussianSimple},
    std::pair{BeamType::kCervenyCartesian, engine::BeamOptions::BeamKind::kCervenyCartesian},
    std::pair{BeamType::kCervenyRayCentered, engine::BeamOptions::BeamKind::kCervenyRayCentered}
};
constexpr std::array kBeamWidths{
    std::pair{BeamWidth::kMinimum, engine::BeamOptions::BeamWidthKind::kMinimum},
    std::pair{BeamWidth::kSpaceFilling, engine::BeamOptions::BeamWidthKind::kSpaceFilling},
    std::pair{BeamWidth::kWkb, engine::BeamOptions::BeamWidthKind::kWKB},
    std::pair{BeamWidth::kCerveny, engine::BeamOptions::BeamWidthKind::kCerveny},
    std::pair{BeamWidth::kNone, engine::BeamOptions::BeamWidthKind::kNone}
};
constexpr std::array kBeamCurvatures{
    std::pair{BeamCurvature::kSingle, engine::BeamOptions::BeamCurvatureKind::kSingle},
    std::pair{BeamCurvature::kDouble, engine::BeamOptions::BeamCurvatureKind::kDouble},
    std::pair{BeamCurvature::kZero, engine::BeamOptions::BeamCurvatureKind::kZero}
};
constexpr std::array kFieldModes{
    std::pair{FieldMode::kIncoherent, engine::RunMode::kIncoherent},
    std::pair{FieldMode::kCoherent, engine::RunMode::kCoherent},
    std::pair{FieldMode::kSemiCoherent, engine::RunMode::kSemiCoherent}
};
constexpr std::array kSoundSpeedInterpolations{
    std::pair{SoundSpeedInterpolation::kLinear, engine::SspMode::kLinear},
    std::pair{SoundSpeedInterpolation::kN2Linear, engine::SspMode::kN2Linear},
    std::pair{SoundSpeedInterpolation::kPchip, engine::SspMode::kPchip},
    std::pair{SoundSpeedInterpolation::kCubic, engine::SspMode::kCubic},
    std::pair{SoundSpeedInterpolation::kQuadratic, engine::SspMode::kQuad}
};
constexpr std::array kBottomBoundaries{
    std::pair{BottomBoundary::kHalfSpace, engine::BoundaryCondition::kHalfSpace},
    std::pair{BottomBoundary::kVacuum, engine::BoundaryCondition::kVacuum},
    std::pair{BottomBoundary::kRigid, engine::BoundaryCondition::kRigid}
};
constexpr std::array kSurfaceBoundaries{
    std::pair{SurfaceBoundary::kVacuum, engine::BoundaryCondition::kVacuum},
    std::pair{SurfaceBoundary::kRigid, engine::BoundaryCondition::kRigid}
};
template <class TSource, class TTarget, std::size_t Size>
TTarget ToEngine(TSource value, const std::array<std::pair<TSource, TTarget>, Size>& choices)
{
    for (const auto& [source, target] : choices) {
        if (source == value) {
            return target;
        }
    }
    throw std::invalid_argument("声学选项没有对应的原核枚举");
}
engine::VectorXd ToEigen(const std::vector<double>& values)
{
    return Eigen::Map<const Eigen::VectorXd>(values.data(), static_cast<Eigen::Index>(values.size()));
}
void SetHalfSpace(engine::HSInfo& halfSpace, const BottomMaterial& material, double depth)
{
    halfSpace.depth = depth;
    halfSpace.alphaR = material.compressionalSpeedMps;
    halfSpace.alphaI = material.compressionalAttenuationDbPerWavelength;
    halfSpace.betaR = material.shearSpeedMps;
    halfSpace.betaI = material.shearAttenuationDbPerWavelength;
    halfSpace.rho = material.densityGPerCm3;
    halfSpace.bc = engine::BoundaryCondition::kHalfSpace;
}
engine::HSInfo2 MaterialAt(const BottomMaterial& material, double depth, engine::EngineParameters& params)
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
void SetBoundary(engine::EngineParameters& params, const AcousticMedium& environment, const SolverParameters& solver)
{
    params.attenUnit = ToEngine(solver.absorptionModel, kAbsorptionModes);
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

std::optional<SolverFailure> SectionSolve::PrepareInput()
{
    auto checked = InputContract::Check(m_input);
    if (const auto* failure = std::get_if<InputFailure>(&checked)) {
        return SolverFailure{SolverFailureCode::kInvalidInput, failure->message};
    }
    m_contract = std::get<InputContract>(std::move(checked));
    const auto& contract = *m_contract;
    // 成功合同只含标量；输入校验优先于预算拒绝，随后才复制有效参数中的动态阵元。
    RequirePeak(
        AddBytes(sizeof(EngineStorage), ArrayBytes(m_input.solver.verticalArray.elementDepthsM.size(), sizeof(double)))
    );
    const auto& input = m_input;
    try {
        m_engine = std::make_unique<EngineStorage>();
        auto& params = m_engine->parameters;
        auto& result = m_engine->result;
        result.effectiveParameters = input.solver;
        contract.ApplyTo(result.effectiveParameters);
        m_engine->frequency.freq = input.frequencyHz;
        m_engine->frequency.nfreq = 1;
        using Ssp = engine::SspMode;
        auto& beam = m_engine->beam;
        beam.beamType.SetBeamType(ToEngine(input.solver.beamType, kBeamTypes));
        beam.beamType.SetBeamWidthType(ToEngine(input.solver.beamWidth, kBeamWidths));
        beam.beamType.SetBeamCurvatureType(ToEngine(input.solver.beamCurvature, kBeamCurvatures));
        beam.beamType.SetBeamShiftType(
            input.solver.beamShift ? engine::BeamOptions::BeamShiftKind::kShift
                                   : engine::BeamOptions::BeamShiftKind::kNone
        );
        beam.runType = ToEngine(contract.fieldMode, kFieldModes);
        beam.sourceType = engine::SourceMode::kPoint;
        beam.gridType = engine::GridMode::kRectangular;
        // 原 JSON 入口 box/deltas 使用 float；保留这一有效参数量化。
        beam.box.r = result.effectiveParameters.boxRangeM;
        beam.box.z = result.effectiveParameters.boxDepthM;
        beam.deltas = result.effectiveParameters.stepM;
        beam.autoDeltas = contract.automaticStep;
        beam.epsMultiplier = 1.0f;
        beam.rLoop = 100.0f;
        beam.nimage = 3;
        beam.iBeamWindow = 5;
        beam.component = ' ';
        auto& pos = m_engine->positions;
        pos.nSx = 1;
        pos.nSy = 1;
        pos.nRr = static_cast<int>(input.grid.rangeCount);
        pos.nRz = static_cast<int>(input.grid.depthCount);
        pos.nRzPerRange = pos.nRz;
        // Axis 返回的标准容器与转换得到的 Eigen 轴在赋值表达式内同时存活。
        RequirePeak(AddBytes(
            ArrayBytes(input.grid.rangeCount, sizeof(double)), EigenBytes(input.grid.rangeCount, sizeof(double))
        ));
        pos.rr = ToEigen(InputContract::Axis(input.grid.startRangeM, input.grid.endRangeM, input.grid.rangeCount));
        RequirePeak(AddBytes(
            ArrayBytes(input.grid.depthCount, sizeof(double)), EigenBytes(input.grid.depthCount, sizeof(double))
        ));
        pos.rz = ToEigen(InputContract::Axis(input.grid.startDepthM, input.grid.endDepthM, input.grid.depthCount));
        if (pos.nRr >= 2) {
            pos.deltaR = pos.rr[pos.nRr - 1] - pos.rr[pos.nRr - 2];
        }
        auto& array = params.txVerticalArray;
        array.enable = input.solver.verticalArray.enabled;
        array.centerDepth = input.sourceDepthM;
        array.elementSpacing = input.solver.verticalArray.elementSpacingM;
        array.elementCount = static_cast<int>(input.solver.verticalArray.elementCount);
        RequirePeak(ArrayBytes(input.solver.verticalArray.elementDepthsM.size(), sizeof(double)));
        array.elementDepths = input.solver.verticalArray.elementDepthsM;
        array.steerAngleDeg = input.solver.verticalArray.steeringAngleDeg;
        array.normalizePower = input.solver.verticalArray.normalizePower;
        array.phaseSign = input.solver.verticalArray.phaseSign;
        if (array.enable) {
            const auto elements =
                array.elementDepths.empty() ? static_cast<std::size_t>(array.elementCount) : array.elementDepths.size();
            RequirePeak(AddBytes(ArrayBytes(elements, sizeof(double)), EigenBytes(elements, sizeof(double))));
            pos.sz = ToEigen(engine::BuildTxArrayDepths(array));
        } else {
            RequirePeak(EigenBytes(1, sizeof(double)));
            pos.sz = engine::VectorXd::Constant(1, input.sourceDepthM);
        }
        pos.nSz = static_cast<int>(pos.sz.size());
        auto& angles = m_engine->angles;
        angles.nalpha = static_cast<int>(input.solver.rayCount);
        RequirePeak(EigenBytes(input.solver.rayCount, sizeof(double)));
        engine::Linspace(
            result.effectiveParameters.minLaunchAngleDeg, result.effectiveParameters.maxLaunchAngleDeg, angles.nalpha,
            angles.alpha
        );
        for (Eigen::Index index = 0; index < angles.alpha.size(); ++index) {
            angles.alpha[index] *= engine::kDegRad;
        }
        angles.dalpha = (angles.alpha[angles.nalpha - 1] - angles.alpha[0]) / (angles.nalpha - 1);
        auto& sound = m_engine->soundSpeed;
        const auto& environmentSound = input.medium.soundSpeed;
        RequirePeak(EigenBytes(environmentSound.depthM.size(), sizeof(double)));
        sound.z = ToEigen(environmentSound.depthM);
        sound.nPts = static_cast<int>(sound.z.size());
        sound.nz = sound.nPts;
        RequirePeak(EigenBytes(environmentSound.depthM.size(), sizeof(double)));
        sound.rho = engine::VectorXd::Ones(sound.nPts);
        RequirePeak(EigenBytes(environmentSound.depthM.size(), sizeof(double)));
        sound.alphaI = engine::VectorXd::Zero(sound.nPts);
        RequirePeak(EigenBytes(environmentSound.depthM.size(), sizeof(double)));
        sound.betaR = engine::VectorXd::Zero(sound.nPts);
        RequirePeak(EigenBytes(environmentSound.depthM.size(), sizeof(double)));
        sound.betaI = engine::VectorXd::Zero(sound.nPts);
        sound.attenUnit = ToEngine(input.solver.absorptionModel, kAbsorptionModes);
        sound.type = ToEngine(result.effectiveParameters.soundSpeedInterpolation, kSoundSpeedInterpolations);
        if (environmentSound.rangeM.empty()) {
            sound.nr = 1;
            RequirePeak(EigenBytes(environmentSound.speedMps.size(), sizeof(double)));
            sound.alphaR = ToEigen(environmentSound.speedMps);
        } else {
            sound.is2D = true;
            sound.nr = static_cast<int>(environmentSound.rangeM.size());
            RequirePeak(EigenBytes(environmentSound.rangeM.size(), sizeof(double)));
            sound.seg.r = ToEigen(environmentSound.rangeM);
            RequirePeak(EigenBytes(environmentSound.speedMps.size(), sizeof(double)));
            sound.cMat.resize(sound.nPts, sound.nr);
            for (int depthIndex = 0; depthIndex < sound.nPts; ++depthIndex) {
                for (int rangeIndex = 0; rangeIndex < sound.nr; ++rangeIndex) {
                    sound.cMat(depthIndex, rangeIndex) =
                        environmentSound.speedMps[static_cast<std::size_t>(depthIndex) * sound.nr + rangeIndex];
                }
            }
            RequirePeak(EigenBytes(environmentSound.depthM.size(), sizeof(double)));
            sound.alphaR = sound.cMat.col(0);
        }
        const auto bottomPoints =
            input.medium.bathymetry.rangeM.empty() ? 2U : AddBytes(input.medium.bathymetry.rangeM.size(), 2);
        // 仅使用平面或线性边界，原核不创建曲线法向量临时数组。
        RequirePeak(AddBytes(EigenBytes(2, sizeof(engine::BdryPt)), EigenBytes(bottomPoints, sizeof(engine::BdryPt))));
        SetBoundary(params, input.medium, input.solver);
        params.bdry->bot.hs.bc = ToEngine(input.solver.bottomBoundary, kBottomBoundaries);
        params.bdry->top.hs.bc = ToEngine(input.solver.surfaceBoundary, kSurfaceBoundaries);
        const auto depthCount = environmentSound.depthM.size();
        auto interpolationBytes = ArrayBytes(2, EigenBytes(depthCount, sizeof(std::complex<double>)));
        if (sound.type == Ssp::kN2Linear) {
            interpolationBytes =
                AddBytes(interpolationBytes, ArrayBytes(2, EigenBytes(depthCount, sizeof(std::complex<double>))));
        } else if (sound.type == Ssp::kPchip) {
            interpolationBytes =
                AddBytes(interpolationBytes, ArrayBytes(2, EigenBytes(depthCount, 4 * sizeof(std::complex<double>))));
        } else if (sound.type == Ssp::kCubic) {
            interpolationBytes = AddBytes(interpolationBytes, EigenBytes(depthCount, 4 * sizeof(std::complex<double>)));
        } else if (sound.type == Ssp::kQuad) {
            interpolationBytes = AddBytes(
                interpolationBytes,
                EigenBytes(depthCount - 1, ArrayBytes(environmentSound.rangeM.size(), sizeof(double)))
            );
        }
        // PrepareSoundSpeed 的模式专属矩阵与 c/cz 同时存活；PCHIP/Spline 原地使用这些矩阵。
        RequirePeak(interpolationBytes);
        engine::PrepareSoundSpeed(params);
        auto& pattern = m_engine->sourcePattern;
        pattern.nsbpPts = 2;
        RequirePeak(ArrayBytes(2, EigenBytes(2, sizeof(double))));
        pattern.theta.resize(2);
        pattern.pat.resize(2);
        pattern.theta << -180.0, 180.0;
        pattern.pat << 1.0, 1.0;
        return std::nullopt;
    } catch (const std::invalid_argument& failure) {
        return SolverFailure{SolverFailureCode::kInvalidInput, failure.what()};
    } catch (const std::runtime_error& failure) {
        return SolverFailure{SolverFailureCode::kInvalidInput, failure.what()};
    }
}
}  // namespace dcp::acoustic

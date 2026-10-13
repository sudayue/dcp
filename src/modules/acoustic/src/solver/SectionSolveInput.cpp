#include "SectionSolve.h"

// 输入转换只消费本次已验证合同，所有原核存储由所属求解对象拥有。
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

#include "engine/Attenuation.h"
#include "engine/Boundary.h"
#include "engine/Interpolation.h"
#include "engine/SoundSpeed.h"
#include "engine/VerticalArray.h"

namespace dcp::acoustic {
namespace {
// 业务枚举与原核枚举独立维护；配对表不依赖声明顺序或底层编号。
struct AttenuationChoice
{
    AttenuationUnit unit;
    AbsorptionModel model;
    engine::AttenuationMode mode;
};
constexpr std::array kAttenuationModes{
    AttenuationChoice{
        AttenuationUnit::kDbPerWavelength, AbsorptionModel::kNone, engine::AttenuationMode::kDbPerWavelength
    },
    AttenuationChoice{
        AttenuationUnit::kDbPerWavelength, AbsorptionModel::kThorp, engine::AttenuationMode::kDbPerLambdaThorpe
    },
    AttenuationChoice{
        AttenuationUnit::kDbPerWavelength, AbsorptionModel::kFrancoisGarrison,
        engine::AttenuationMode::kDbPerLambdaFrancGarr
    },
    AttenuationChoice{
        AttenuationUnit::kDbPerMeterKilohertz, AbsorptionModel::kNone, engine::AttenuationMode::kDBPerMKHz
    },
    AttenuationChoice{
        AttenuationUnit::kDbPerMeterKilohertz, AbsorptionModel::kThorp, engine::AttenuationMode::kDBPerMKHzThorpe
    },
    AttenuationChoice{
        AttenuationUnit::kDbPerMeterKilohertz, AbsorptionModel::kFrancoisGarrison,
        engine::AttenuationMode::kDBPerMKHzFrancGarr
    },
    AttenuationChoice{AttenuationUnit::kParameterLoss, AbsorptionModel::kNone, engine::AttenuationMode::kParamsLose},
    AttenuationChoice{
        AttenuationUnit::kParameterLoss, AbsorptionModel::kThorp, engine::AttenuationMode::kParamsLoseThorpe
    },
    AttenuationChoice{
        AttenuationUnit::kParameterLoss, AbsorptionModel::kFrancoisGarrison,
        engine::AttenuationMode::kParamsLoseFrancGarr
    },
    AttenuationChoice{AttenuationUnit::kDbPerMeter, AbsorptionModel::kNone, engine::AttenuationMode::kDBPerM},
    AttenuationChoice{AttenuationUnit::kDbPerMeter, AbsorptionModel::kThorp, engine::AttenuationMode::kDBPerMThorpe},
    AttenuationChoice{
        AttenuationUnit::kDbPerMeter, AbsorptionModel::kFrancoisGarrison, engine::AttenuationMode::kDBPerMFrancGarr
    },
    AttenuationChoice{AttenuationUnit::kNepersPerMeter, AbsorptionModel::kNone, engine::AttenuationMode::kNepersPerM},
    AttenuationChoice{
        AttenuationUnit::kNepersPerMeter, AbsorptionModel::kThorp, engine::AttenuationMode::kNepersPerMThorpe
    },
    AttenuationChoice{
        AttenuationUnit::kNepersPerMeter, AbsorptionModel::kFrancoisGarrison,
        engine::AttenuationMode::kNepersPerMFrancGarr
    },
    AttenuationChoice{AttenuationUnit::kQualityFactor, AbsorptionModel::kNone, engine::AttenuationMode::kQualityFactor},
    AttenuationChoice{
        AttenuationUnit::kQualityFactor, AbsorptionModel::kThorp, engine::AttenuationMode::kQualityFactorThorpe
    },
    AttenuationChoice{
        AttenuationUnit::kQualityFactor, AbsorptionModel::kFrancoisGarrison,
        engine::AttenuationMode::kQualityFactorFrancGarr
    }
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
    halfSpace.alphaR = material.compressionalSpeed;
    halfSpace.alphaI = material.compressionalAttenuation;
    halfSpace.betaR = material.shearSpeed;
    halfSpace.betaI = material.shearAttenuation;
    halfSpace.rho = material.density;
    halfSpace.bc = engine::BoundaryCondition::kHalfSpace;
}
engine::HSInfo2 MaterialAt(const BottomMaterial& material, double depth, engine::EngineParameters& params)
{
    engine::HSInfo2 output{};
    output.depth = depth;
    output.alphaR = material.compressionalSpeed;
    output.alphaI = material.compressionalAttenuation;
    output.betaR = material.shearSpeed;
    output.betaI = material.shearAttenuation;
    output.rho = material.density;
    output.cP = engine::ComplexSoundSpeed(output.alphaR, output.alphaI, params.freqinfo->freq, params.attenUnit);
    output.cS = engine::ComplexSoundSpeed(output.betaR, output.betaI, params.freqinfo->freq, params.attenUnit);
    return output;
}
engine::AttenuationMode ToAttenuationMode(const SolverParameters& solver)
{
    const auto selected =
        std::find_if(kAttenuationModes.begin(), kAttenuationModes.end(), [&solver](const auto& choice) {
            return choice.unit == solver.attenuationUnit && choice.model == solver.absorptionModel;
        });
    if (selected == kAttenuationModes.end()) {
        throw std::invalid_argument("衰减单位及吸收模型没有对应的原核枚举");
    }
    return selected->mode;
}
void SetBoundary(engine::EngineParameters& params, const AcousticMedium& environment, const SolverParameters& solver)
{
    params.attenUnit = ToAttenuationMode(solver);
    params.ft = 1000.0;
    params.bdry->top.hs.depth = 0.0;
    auto& bottom = params.bdry->bot.hs;
    // 原物理入口半空间在完整 SSP 末层；沿程地形仍保持自己的实际水深。
    SetHalfSpace(bottom, environment.bottomMaterials.front(), environment.soundSpeed.depth.back());
    bottom.cP = engine::ComplexSoundSpeed(bottom.alphaR, bottom.alphaI, params.freqinfo->freq, params.attenUnit);
    bottom.cS = engine::ComplexSoundSpeed(bottom.betaR, bottom.betaI, params.freqinfo->freq, params.attenUnit);
    params.natiPts = 2;
    params.top.resize(1, 2);
    params.top(0).x = engine::Vector2d(-engine::kInfiniteRange, 0.0);
    params.top(1).x = engine::Vector2d(engine::kInfiniteRange, 0.0);
    params.atiType = engine::BoundaryShapeMode::kNone;
    const auto& bathymetry = environment.bathymetry;
    if (bathymetry.range.empty()) {
        params.nbtyPts = 2;
        params.bot.resize(1, 2);
        params.bot(0).x = engine::Vector2d(-engine::kInfiniteRange, bottom.depth);
        params.bot(1).x = engine::Vector2d(engine::kInfiniteRange, bottom.depth);
        params.btyType = engine::BoundaryShapeMode::kNone;
    } else {
        const auto count = bathymetry.range.size();
        params.nbtyPts = static_cast<int>(count + 2);
        params.bot.resize(1, params.nbtyPts);
        for (std::size_t index = 0; index < count; ++index) {
            auto& point = params.bot(static_cast<Eigen::Index>(index + 1));
            point.x = engine::Vector2d(bathymetry.range[index], bathymetry.waterDepth[index]);
            const auto& material = environment.bottomRange.empty() ? environment.bottomMaterials.front()
                                                                   : environment.bottomMaterials[index];
            point.hs = MaterialAt(material, bathymetry.waterDepth[index], params);
        }
        params.bot(0) = params.bot(1);
        params.bot(0).x.x() = -engine::kInfiniteRange;
        params.bot(params.nbtyPts - 1) = params.bot(params.nbtyPts - 2);
        params.bot(params.nbtyPts - 1).x.x() = engine::kInfiniteRange;
        params.btyType = environment.bottomRange.empty() ? engine::BoundaryShapeMode::kLinearShort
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
    RequirePeak(AddBytes(
        sizeof(EngineStorage), ArrayBytes(m_input.solver.verticalArray.actual.elementDepths.size(), sizeof(double))
    ));
    const auto& input = m_input;
    try {
        m_engine = std::make_unique<EngineStorage>();
        auto& params = m_engine->parameters;
        auto& result = m_engine->result;
        result.effectiveParameters = input.solver;
        contract.ApplyTo(result.effectiveParameters);
        m_engine->frequency.freq = input.frequency;
        m_engine->frequency.nfreq = 1;
        using Ssp = engine::SspMode;
        auto& beam = m_engine->beam;
        beam.beamType.SetBeamType(ToEngine(input.solver.settings.beamType, kBeamTypes));
        beam.beamType.SetBeamWidthType(ToEngine(input.solver.settings.beamWidth, kBeamWidths));
        beam.beamType.SetBeamCurvatureType(ToEngine(input.solver.settings.beamCurvature, kBeamCurvatures));
        beam.beamType.SetBeamShiftType(
            input.solver.settings.beamShift ? engine::BeamOptions::BeamShiftKind::kShift
                                            : engine::BeamOptions::BeamShiftKind::kNone
        );
        beam.runType = ToEngine(contract.fieldMode, kFieldModes);
        beam.sourceType = engine::SourceMode::kPoint;
        beam.gridType = engine::GridMode::kRectangular;
        // 原 JSON 入口 box/deltas 使用 float；保留这一有效参数量化。
        beam.box.r = result.effectiveParameters.settings.boxRange;
        beam.box.z = result.effectiveParameters.settings.boxDepth;
        beam.deltas = result.effectiveParameters.settings.step;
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
        pos.rr = ToEigen(InputContract::Axis(input.grid.startRange, input.grid.endRange, input.grid.rangeCount));
        RequirePeak(AddBytes(
            ArrayBytes(input.grid.depthCount, sizeof(double)), EigenBytes(input.grid.depthCount, sizeof(double))
        ));
        pos.rz = ToEigen(InputContract::Axis(input.grid.startDepth, input.grid.endDepth, input.grid.depthCount));
        if (pos.nRr >= 2) {
            pos.deltaR = pos.rr[pos.nRr - 1] - pos.rr[pos.nRr - 2];
        }
        auto& array = params.txVerticalArray;
        array.enable = input.solver.verticalArray.enabled;
        array.centerDepth = input.sourceDepth;
        array.elementSpacing = input.solver.verticalArray.elementSpacing;
        array.elementCount = static_cast<int>(input.solver.verticalArray.elementCount);
        RequirePeak(ArrayBytes(input.solver.verticalArray.actual.elementDepths.size(), sizeof(double)));
        array.actual.elementDepths = input.solver.verticalArray.actual.elementDepths;
        array.actual.steeringAngle = input.solver.verticalArray.actual.steeringAngle;
        array.actual.normalizePower = input.solver.verticalArray.actual.normalizePower;
        array.actual.phaseSign = input.solver.verticalArray.actual.phaseSign;
        if (array.enable) {
            const auto elements = array.actual.elementDepths.empty() ? static_cast<std::size_t>(array.elementCount)
                                                                     : array.actual.elementDepths.size();
            RequirePeak(AddBytes(ArrayBytes(elements, sizeof(double)), EigenBytes(elements, sizeof(double))));
            pos.sz = ToEigen(engine::BuildTxArrayDepths(array));
        } else {
            RequirePeak(EigenBytes(1, sizeof(double)));
            pos.sz = engine::VectorXd::Constant(1, input.sourceDepth);
        }
        pos.nSz = static_cast<int>(pos.sz.size());
        auto& angles = m_engine->angles;
        angles.nalpha = static_cast<int>(input.solver.settings.rayCount);
        RequirePeak(EigenBytes(input.solver.settings.rayCount, sizeof(double)));
        engine::Linspace(
            result.effectiveParameters.settings.minLaunchAngle, result.effectiveParameters.settings.maxLaunchAngle,
            angles.nalpha, angles.alpha
        );
        for (Eigen::Index index = 0; index < angles.alpha.size(); ++index) {
            angles.alpha[index] *= engine::kDegRad;
        }
        angles.dalpha = (angles.alpha[angles.nalpha - 1] - angles.alpha[0]) / (angles.nalpha - 1);
        auto& sound = m_engine->soundSpeed;
        const auto& environmentSound = input.medium.soundSpeed;
        RequirePeak(EigenBytes(environmentSound.depth.size(), sizeof(double)));
        sound.z = ToEigen(environmentSound.depth);
        sound.nPts = static_cast<int>(sound.z.size());
        sound.nz = sound.nPts;
        RequirePeak(EigenBytes(environmentSound.depth.size(), sizeof(double)));
        sound.rho = engine::VectorXd::Ones(sound.nPts);
        RequirePeak(EigenBytes(environmentSound.depth.size(), sizeof(double)));
        sound.alphaI = engine::VectorXd::Zero(sound.nPts);
        RequirePeak(EigenBytes(environmentSound.depth.size(), sizeof(double)));
        sound.betaR = engine::VectorXd::Zero(sound.nPts);
        RequirePeak(EigenBytes(environmentSound.depth.size(), sizeof(double)));
        sound.betaI = engine::VectorXd::Zero(sound.nPts);
        sound.attenUnit = ToAttenuationMode(input.solver);
        sound.type = ToEngine(result.effectiveParameters.settings.soundSpeedInterpolation, kSoundSpeedInterpolations);
        if (environmentSound.range.empty()) {
            sound.nr = 1;
            RequirePeak(EigenBytes(environmentSound.speed.size(), sizeof(double)));
            sound.alphaR = ToEigen(environmentSound.speed);
        } else {
            sound.is2D = true;
            sound.nr = static_cast<int>(environmentSound.range.size());
            RequirePeak(EigenBytes(environmentSound.range.size(), sizeof(double)));
            sound.seg.r = ToEigen(environmentSound.range);
            RequirePeak(EigenBytes(environmentSound.speed.size(), sizeof(double)));
            sound.cMat.resize(sound.nPts, sound.nr);
            for (int depthIndex = 0; depthIndex < sound.nPts; ++depthIndex) {
                for (int rangeIndex = 0; rangeIndex < sound.nr; ++rangeIndex) {
                    sound.cMat(depthIndex, rangeIndex) =
                        environmentSound.speed[static_cast<std::size_t>(depthIndex) * sound.nr + rangeIndex];
                }
            }
            RequirePeak(EigenBytes(environmentSound.depth.size(), sizeof(double)));
            sound.alphaR = sound.cMat.col(0);
        }
        const auto bottomPoints =
            input.medium.bathymetry.range.empty() ? 2U : AddBytes(input.medium.bathymetry.range.size(), 2);
        // 仅使用平面或线性边界，原核不创建曲线法向量临时数组。
        RequirePeak(AddBytes(EigenBytes(2, sizeof(engine::BdryPt)), EigenBytes(bottomPoints, sizeof(engine::BdryPt))));
        SetBoundary(params, input.medium, input.solver);
        params.bdry->bot.hs.bc = ToEngine(input.solver.bottomBoundary, kBottomBoundaries);
        params.bdry->top.hs.bc = ToEngine(input.solver.surfaceBoundary, kSurfaceBoundaries);
        const auto depthCount = environmentSound.depth.size();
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
                EigenBytes(depthCount - 1, ArrayBytes(environmentSound.range.size(), sizeof(double)))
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

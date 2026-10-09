#ifndef DCP_ACOUSTIC_SOLVER_PARAMETERS_H
#define DCP_ACOUSTIC_SOLVER_PARAMETERS_H

#include <cstddef>
#include <vector>

namespace dcp::acoustic {
/** @brief 原 FastAcoustic 已输出 TL 的三种声场累积模式。 */
enum class FieldMode
{
    kIncoherent = 0,
    kCoherent = 1,
    kSemiCoherent = 2
};
/** @brief 传播波束；与原 G/g/B/b/S/C/R 选择一一对应。 */
enum class BeamType
{
    kGeometricCartesian = 0,
    kGeometricRayCentered = 1,
    kGaussianCartesian = 2,
    kGaussianRayCentered = 3,
    kGaussianSimple = 4,
    kCervenyCartesian = 5,
    kCervenyRayCentered = 6
};
enum class BeamWidth
{
    kMinimum = 0,
    kSpaceFilling = 1,
    kWkb = 2,
    kCerveny = 3,
    kNone = 4
};
enum class BeamCurvature
{
    kSingle = 0,
    kDouble = 1,
    kZero = 2
};
enum class SoundSpeedInterpolation
{
    kLinear = 0,
    kN2Linear = 1,
    kPchip = 2,
    kCubic = 3,
    kQuadratic = 4
};
enum class SurfaceBoundary
{
    kVacuum = 0,
    kRigid = 1
};
/** @brief 原吸收公式选择，保留原 set_AttenUnit 同时作用于水体与底质的行为。 */
enum class AbsorptionModel
{
    kNone = 0,
    kThorp = 1,
    kFrancoisGarrison = 2
};
enum class BottomBoundary
{
    kHalfSpace = 0,
    kVacuum = 1,
    kRigid = 2
};
/** @brief 垂直阵的显式配置；所有深度与阵元间距均为米。 */
struct VerticalArrayParameters
{
    bool enabled = false;
    std::size_t elementCount = 0;
    double elementSpacingM = 2.54;
    std::vector<double> elementDepthsM;
    double steeringAngleDeg = 0.0;
    bool normalizePower = true;
    int phaseSign = -1;

    /** @brief 逐值精确比较全部配置，包括未启用时的字段；浮点不使用容差。 */
    bool operator==(const VerticalArrayParameters& other) const
    {
        return enabled == other.enabled && elementCount == other.elementCount &&
               elementSpacingM == other.elementSpacingM && elementDepthsM == other.elementDepthsM &&
               steeringAngleDeg == other.steeringAngleDeg && normalizePower == other.normalizePower &&
               phaseSign == other.phaseSign;
    }
    bool operator!=(const VerticalArrayParameters& other) const { return !(*this == other); }
};
/** @brief 求解参数；角度为度，步长为米。零步长沿用原自动步长规则。 */
struct SolverParameters
{
    FieldMode fieldMode = FieldMode::kIncoherent;
    BeamType beamType = BeamType::kGeometricCartesian;
    BeamWidth beamWidth = BeamWidth::kMinimum;
    BeamCurvature beamCurvature = BeamCurvature::kSingle;
    bool beamShift = false;
    SoundSpeedInterpolation soundSpeedInterpolation = SoundSpeedInterpolation::kLinear;
    SurfaceBoundary surfaceBoundary = SurfaceBoundary::kVacuum;
    BottomBoundary bottomBoundary = BottomBoundary::kHalfSpace;
    AbsorptionModel absorptionModel = AbsorptionModel::kNone;
    std::size_t rayCount = 1001;
    double minLaunchAngleDeg = -80.0;
    double maxLaunchAngleDeg = 80.0;
    double stepM = 0.0;
    double boxRangeM = 0.0;
    double boxDepthM = 0.0;
    VerticalArrayParameters verticalArray;

    /** @brief 逐值精确比较固定求解配置；不进行单位转换、参数归一化或浮点容差判断。 */
    bool operator==(const SolverParameters& other) const
    {
        return fieldMode == other.fieldMode && beamType == other.beamType && beamWidth == other.beamWidth &&
               beamCurvature == other.beamCurvature && beamShift == other.beamShift &&
               soundSpeedInterpolation == other.soundSpeedInterpolation && surfaceBoundary == other.surfaceBoundary &&
               bottomBoundary == other.bottomBoundary && absorptionModel == other.absorptionModel &&
               rayCount == other.rayCount && minLaunchAngleDeg == other.minLaunchAngleDeg &&
               maxLaunchAngleDeg == other.maxLaunchAngleDeg && stepM == other.stepM && boxRangeM == other.boxRangeM &&
               boxDepthM == other.boxDepthM && verticalArray == other.verticalArray;
    }
    bool operator!=(const SolverParameters& other) const { return !(*this == other); }
};
/** @brief 请求矩形接收网格；实际坐标轴由求解器返回。 */
struct ReceiverGrid
{
    double startRangeM = 0.0;
    double endRangeM = 0.0;
    std::size_t rangeCount = 0;
    double startDepthM = 0.0;
    double endDepthM = 0.0;
    std::size_t depthCount = 0;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_SOLVER_PARAMETERS_H

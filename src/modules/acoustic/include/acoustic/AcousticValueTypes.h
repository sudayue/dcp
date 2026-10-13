#ifndef DCP_ACOUSTIC_ACOUSTIC_VALUE_TYPES_H
#define DCP_ACOUSTIC_ACOUSTIC_VALUE_TYPES_H

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace dcp::acoustic {
/** @brief ACT/MIX 沿用双源逐点 dB 算术平均，方位不反转。 */
enum class CalculationMode
{
    kSingle = 0,
    kAct = 1,
    kMix = 2
};
enum class SourceRole
{
    kSingle = 0,
    kTransmit = 1,
    kReceive = 2
};

/** @brief 显式半空间材料；衰减按 AttenuationUnit 解释，密度单位 g/cm³，零值不表示默认材料。 */
struct BottomMaterial
{
    double compressionalSpeed = 0.0;        ///< 单位：m/s。
    double compressionalAttenuation = 0.0;  ///< 单位由 AttenuationUnit 决定。
    double shearSpeed = 0.0;                ///< 单位：m/s。
    double shearAttenuation = 0.0;          ///< 单位由 AttenuationUnit 决定。
    double density = 0.0;                   ///< 单位：g/cm³。
};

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
/** @brief 原六种材料衰减单位；与三种吸收模型独立选择，旧协议缺失时为 dB/波长。 */
enum class AttenuationUnit
{
    kDbPerWavelength = 0,
    kDbPerMeterKilohertz = 1,
    kParameterLoss = 2,
    kDbPerMeter = 3,
    kNepersPerMeter = 4,
    kQualityFactor = 5
};
enum class BottomBoundary
{
    kHalfSpace = 0,
    kVacuum = 1,
    kRigid = 2
};
/** @brief 已展开的实际垂直阵；深度为米、指向角为度，不包含生成阵元的数量或间距。 */
struct VerticalArray
{
    std::vector<double> elementDepths;
    double steeringAngle = 0.0;
    bool normalizePower = true;
    int phaseSign = -1;

    /** @brief 比较实际阵元及相位配置；浮点不使用容差。 */
    bool operator==(const VerticalArray& other) const
    {
        return elementDepths == other.elementDepths && steeringAngle == other.steeringAngle &&
               normalizePower == other.normalizePower && phaseSign == other.phaseSign;
    }
    bool operator!=(const VerticalArray& other) const { return !(*this == other); }
};
/** @brief 声源频率为 Hz、深度为米；array 缺失表示单点声源。 */
struct Source
{
    double frequency = 0.0;
    double depth = 0.0;
    std::optional<VerticalArray> array;

    /** @brief 比较全部已准备声源值及阵列 presence，不重新量化。 */
    bool operator==(const Source& other) const
    {
        return frequency == other.frequency && depth == other.depth && array == other.array;
    }
    bool operator!=(const Source& other) const { return !(*this == other); }
};
/** @brief 唯一求解设置值；角度为度，步长与箱体为米，零步长保留原自动步长含义。 */
struct SolverSettings
{
    FieldMode fieldMode = FieldMode::kIncoherent;
    BeamType beamType = BeamType::kGeometricCartesian;
    BeamWidth beamWidth = BeamWidth::kMinimum;
    BeamCurvature beamCurvature = BeamCurvature::kSingle;
    bool beamShift = false;
    SoundSpeedInterpolation soundSpeedInterpolation = SoundSpeedInterpolation::kLinear;
    std::size_t rayCount = 1001;
    double minLaunchAngle = -80.0;
    double maxLaunchAngle = 80.0;
    double step = 0.0;
    double boxRange = 0.0;
    double boxDepth = 0.0;

    /** @brief 比较全部求解设置，不转换单位、规范化或使用浮点容差。 */
    bool operator==(const SolverSettings& other) const
    {
        return fieldMode == other.fieldMode && beamType == other.beamType && beamWidth == other.beamWidth &&
               beamCurvature == other.beamCurvature && beamShift == other.beamShift &&
               soundSpeedInterpolation == other.soundSpeedInterpolation && rayCount == other.rayCount &&
               minLaunchAngle == other.minLaunchAngle && maxLaunchAngle == other.maxLaunchAngle && step == other.step &&
               boxRange == other.boxRange && boxDepth == other.boxDepth;
    }
    bool operator!=(const SolverSettings& other) const { return !(*this == other); }
};
/** @brief 自有实际坐标轴，ranges 和 depths 的单位均为米，不由声明网格重建。 */
struct Grid
{
    std::vector<double> ranges;
    std::vector<double> depths;
};
/** @brief 唯一业务声场；loss[depthIndex * grid.ranges.size() + rangeIndex]，值为 double dB。 */
struct SoundField
{
    Grid grid;
    std::vector<double> loss;
};
/** @brief minimum 对应所附矩阵；displayThreshold 保留原裁剪前显示阈值，显式零值有效。 */
struct FieldStatistics
{
    std::optional<double> minimum;
    std::optional<double> displayThreshold;
};
/** @brief 自有声场与统计；data 缺失时 minimum 必须缺失，可保留显示阈值。 */
struct FieldResult
{
    std::optional<SoundField> data;
    FieldStatistics statistics;
};
/** @brief 请求矩形接收网格；实际坐标轴由求解器返回。 */
struct ReceiverGrid
{
    double startRange = 0.0;  ///< 单位：m。
    double endRange = 0.0;    ///< 单位：m。
    std::size_t rangeCount = 0;
    double startDepth = 0.0;  ///< 单位：m。
    double endDepth = 0.0;    ///< 单位：m。
    std::size_t depthCount = 0;
};

/** @brief 实际数据来源；fingerprint 是读取时的稳定文件标识，观测标志表示实际处理。 */
struct DataSourceRecord
{
    std::string datasetId;
    std::string quantity;
    std::string fingerprint;
    std::size_t timeIndex = 0;
    bool observationsApplied = false;

    /** @brief 比较完整的实际来源身份及处理记录。 */
    bool operator==(const DataSourceRecord& other) const
    {
        return datasetId == other.datasetId && quantity == other.quantity && fingerprint == other.fingerprint &&
               timeIndex == other.timeIndex && observationsApplied == other.observationsApplied;
    }
    bool operator!=(const DataSourceRecord& other) const { return !(*this == other); }
};

/** @brief 声学准备的实际来源、规则和告警；不含传输与求解身份。 */
struct PreparationRecord
{
    std::vector<DataSourceRecord> provenance;
    std::string preparationRule = "global.fast.v1";
    std::vector<std::string> warnings;

    /** @brief 比较完整准备记录；来源和告警均保留顺序。 */
    bool operator==(const PreparationRecord& other) const
    {
        return provenance == other.provenance && preparationRule == other.preparationRule && warnings == other.warnings;
    }
    bool operator!=(const PreparationRecord& other) const { return !(*this == other); }
};

}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_ACOUSTIC_VALUE_TYPES_H
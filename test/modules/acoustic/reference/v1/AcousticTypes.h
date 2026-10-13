#ifndef DCP_ACOUSTIC_ACOUSTIC_TYPES_H_REFERENCE_V1
#define DCP_ACOUSTIC_ACOUSTIC_TYPES_H_REFERENCE_V1

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace dcp::acoustic::reference_v1 {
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

/** @brief 显式半空间材料，衰减单位 dB/波长，密度单位 g/cm³；零值不表示默认材料。 */
struct BottomMaterial
{
    double compressionalSpeed = 0.0;        ///< 单位：m/s。
    double compressionalAttenuation = 0.0;  ///< 单位：dB/波长。
    double shearSpeed = 0.0;                ///< 单位：m/s。
    double shearAttenuation = 0.0;          ///< 单位：dB/波长。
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
/** @brief 垂直阵的显式配置；所有深度与阵元间距均为米。 */
struct VerticalArrayParameters
{
    bool enabled = false;
    std::size_t elementCount = 0;
    double elementSpacing = 2.54;       ///< 单位：m。
    std::vector<double> elementDepths;  ///< 单位：m。
    double steeringAngle = 0.0;         ///< 单位：度。
    bool normalizePower = true;
    int phaseSign = -1;

    /** @brief 逐值精确比较全部配置，包括未启用时的字段；浮点不使用容差。 */
    bool operator==(const VerticalArrayParameters& other) const
    {
        return enabled == other.enabled && elementCount == other.elementCount &&
               elementSpacing == other.elementSpacing && elementDepths == other.elementDepths &&
               steeringAngle == other.steeringAngle && normalizePower == other.normalizePower &&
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
    AttenuationUnit attenuationUnit = AttenuationUnit::kDbPerWavelength;
    std::size_t rayCount = 1001;
    double minLaunchAngle = -80.0;  ///< 单位：度。
    double maxLaunchAngle = 80.0;   ///< 单位：度。
    double step = 0.0;              ///< 单位：m。
    double boxRange = 0.0;          ///< 单位：m。
    double boxDepth = 0.0;          ///< 单位：m。
    VerticalArrayParameters verticalArray;

    /** @brief 逐值精确比较固定求解配置；不进行单位转换、参数归一化或浮点容差判断。 */
    bool operator==(const SolverParameters& other) const
    {
        return fieldMode == other.fieldMode && beamType == other.beamType && beamWidth == other.beamWidth &&
               beamCurvature == other.beamCurvature && beamShift == other.beamShift &&
               soundSpeedInterpolation == other.soundSpeedInterpolation && surfaceBoundary == other.surfaceBoundary &&
               bottomBoundary == other.bottomBoundary && absorptionModel == other.absorptionModel &&
               attenuationUnit == other.attenuationUnit && rayCount == other.rayCount &&
               minLaunchAngle == other.minLaunchAngle && maxLaunchAngle == other.maxLaunchAngle && step == other.step &&
               boxRange == other.boxRange && boxDepth == other.boxDepth && verticalArray == other.verticalArray;
    }
    bool operator!=(const SolverParameters& other) const { return !(*this == other); }
};
/** @brief 已由工况确认的无传播场规格；只声明原索引网格，不负责源深分类或任务执行。 */
struct NoPropagationSpec
{
    double startRange = 0.0;  ///< 第一距离点，单位米。
    double rangeStep = 0.0;   ///< 原索引距离增量，单位米。
    std::size_t rangeCount = 0;
    double depthStep = 0.0;  ///< 原索引深度增量，单位米；输出固定 70 层。
    SolverParameters solver;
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

/** @brief 自有声速场；空距离轴表示一维剖面，否则 speed 按深度主序排列。 */
struct SoundSpeedField
{
    std::vector<double> range;  ///< 单位：m。
    std::vector<double> depth;  ///< 单位：m。
    std::vector<double> speed;  ///< 单位：m/s。
};
/** @brief 水深剖面；空距离轴与一个水深值表示常量水深。 */
struct WaterDepthProfile
{
    std::vector<double> range;       ///< 单位：m。
    std::vector<double> waterDepth;  ///< 单位：m。
};
/** @brief 自有物理介质；底质轴为空且一个材料表示常量，否则与地形采样轴对应。 */
struct AcousticMedium
{
    SoundSpeedField soundSpeed;
    WaterDepthProfile bathymetry;
    std::vector<double> bottomRange;  ///< 单位：m。
    std::vector<BottomMaterial> bottomMaterials;
};

/** @brief 内存断面输入，持有请求参数与全部物理数组；不包含任务或来源信息。 */
struct SectionInput
{
    double frequency = 0.0;    ///< 单位：Hz。
    double sourceDepth = 0.0;  ///< 单位：m。
    ReceiverGrid grid;
    SolverParameters solver;
    AcousticMedium medium;
};

/** @brief 自有 TL 场；tl[depthIndex * range.size() + rangeIndex]，结果独立于输入存活。 */
struct SectionField
{
    std::vector<double> range;  ///< 单位：m。
    std::vector<double> depth;  ///< 单位：m。
    std::vector<double> tl;     ///< 单位：dB。
    double minTl = 0.0;         ///< 单位：dB。
    double displayMinTl = 0.0;  ///< 单位：dB。
    SolverParameters effectiveParameters;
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

/** @brief 自有断面结果。tl 为深度主序，不同断面可以有不同深度轴。
 * @note minTl 是真实最小值；displayMinTl 是原显示范围阈值，两者不得混用。
 * effectiveParameters 按单源或发射/接收角色顺序记录；配对来源必须一致。
 */
struct TlSection
{
    double bearing = 0.0;              ///< 单位：度。
    double frequency = 0.0;            ///< 单位：Hz。
    std::vector<double> sourceDepths;  ///< 单位：m。
    std::vector<double> range;         ///< 单位：m。
    std::vector<double> depth;         ///< 单位：m。
    std::vector<double> tl;            ///< 单位：dB。
    double minTl = 0.0;                ///< 单位：dB。
    double displayMinTl = 0.0;         ///< 单位：dB。
    std::vector<SolverParameters> effectiveParameters;
    std::vector<DataSourceRecord> provenance;
    std::string preparationRule;
    /** @brief 本断面成功计算中的实际修正与参数调整；配对角色共享环境告警。 */
    std::vector<std::string> warnings;
};

/** @brief 观测修正；深度严格递增，rangeScale 单位为米，beta 无量纲。 */
struct SoundSpeedObservation
{
    std::vector<double> depth;  ///< 单位：m。
    std::vector<double> speed;  ///< 单位：m/s。
    double rangeScale = 0.0;    ///< 单位：m。
    double beta = 1.0;
};

struct SectionOutput
{
    double frequency = 0.0;    ///< 单位：Hz。
    double sourceDepth = 0.0;  ///< 单位：m。
    SectionField field;
    PreparationRecord preparation;
};
struct SectionResultContract
{
    double frequency = 0.0;    ///< 单位：Hz。
    double sourceDepth = 0.0;  ///< 单位：m。
    ReceiverGrid grid;
    SolverParameters effectiveParameters;
    PreparationRecord preparation;
};
struct ResultFailure
{
    std::string message;
};

inline constexpr std::size_t kMaxAcousticCells = 2 * 1024 * 1024;
struct InputFailure
{
    std::string message;
};
/** @brief 物理校验后的有效标量；成功路径不分配，保留原请求并只规范化一次。 */
struct InputContract
{
    double boxRange = 0.0;        ///< 单位：m。
    double boxDepth = 0.0;        ///< 单位：m。
    double step = 0.0;            ///< 单位：m。
    double minLaunchAngle = 0.0;  ///< 单位：度。
    double maxLaunchAngle = 0.0;  ///< 单位：度。
    FieldMode fieldMode = FieldMode::kIncoherent;
    SoundSpeedInterpolation soundSpeedInterpolation = SoundSpeedInterpolation::kLinear;
    bool automaticStep = false;

    /** @brief 检查物理值、枚举、维度及覆盖；不分配场数组，失败不返回部分合同。 */
    static std::variant<InputContract, InputFailure> Check(const SectionInput& input);
    /** @brief 共享求解选项支持矩阵与标量检查；允许零箱体供声学准备后续按环境补齐。 */
    static std::optional<InputFailure> CheckParameters(const SolverParameters& solver);
    /** @brief 垂直阵采用相干叠加；其他输入保持请求的声场模式。 */
    static FieldMode EffectiveFieldMode(const SolverParameters& parameters) noexcept;
    /** @brief 按原核的运算顺序生成坐标；单点取起点，非单点强制最后一点为终点。
     * @throws std::invalid_argument 数量为零、超限或坐标无效。
     */
    static std::vector<double> Axis(double start, double end, std::size_t count);
    /** @brief 无额外轴分配地检查实际坐标，采用与 Axis 完全相同的运算顺序。 */
    static bool MatchesAxis(const std::vector<double>& axis, double start, double end, std::size_t count);
    /** @brief 将已确定的有效标量写入自有参数；不重新量化，不改变阵元等容器及其存储。 */
    void ApplyTo(SolverParameters& parameters) const noexcept;
    /** @brief 检查一个角色及其阵元相对海面的深度；声学准备返回前复用此规则检查全部角色。 */
    static std::optional<InputFailure> CheckSource(
        double depthM, double waterDepthM, const VerticalArrayParameters& array
    );
    /** @brief 原阵元深度公式；显式深度优先，否则使用最终角色中心、数量和间距。
     * @throws std::invalid_argument 索引越界；不分配、量化或钳位实际深度。
     */
    static double SourceElementDepth(double sourceDepth, const VerticalArrayParameters& array, std::size_t index);
    /** @brief 半空间材料的有限值、单位范围检查；声学准备可在读取文件前拒绝无效材料。 */
    static bool IsValidMaterial(const BottomMaterial& material);
    /** @brief TL 和两条实际轴的最低字节数；零维度、规模超限或整数溢出返回缺失。 */
    static std::optional<std::size_t> ResultBytes(const ReceiverGrid& grid);

private:
    static constexpr std::size_t kMaxCells = kMaxAcousticCells;
    static constexpr std::size_t kMaxRays = 100000;
    static constexpr std::size_t kMaxElements = 64;
    static void Require(bool condition, const char* message);
    static void RequireAxis(const std::vector<double>& axis, std::size_t minimum);
    static void ValidateInput(const SectionInput& task);
    static std::size_t Add(std::size_t first, std::size_t second);
    static std::size_t Multiply(std::size_t count, std::size_t bytes);
    static bool ValidAxis(double start, double end, std::size_t count);
    static double AxisValue(double start, double end, std::size_t count, std::size_t index);
    static InputContract NormalizeParameters(
        const SolverParameters& requested, const ReceiverGrid& grid, bool twoDimensionalSound
    );
};

inline void InputContract::Require(bool condition, const char* message)
{
    if (!condition) {
        throw std::invalid_argument(message);
    }
}
inline void InputContract::RequireAxis(const std::vector<double>& axis, std::size_t minimum)
{
    Require(axis.size() >= minimum && axis.size() <= kMaxCells, "环境轴长度无效或超出支持范围");
    for (std::size_t index = 0; index < axis.size(); ++index) {
        Require(std::isfinite(axis[index]), "环境坐标含非有限值");
        if (index != 0) {
            Require(axis[index] > axis[index - 1], "环境坐标必须严格递增");
        }
    }
}
inline void InputContract::ValidateInput(const SectionInput& task)
{
    Require(
        std::isfinite(task.frequency) && task.frequency > 0.0 && task.frequency <= 1000000.0 &&
            std::isfinite(task.sourceDepth),
        "声源频率或深度无效"
    );
    const auto& grid = task.grid;
    Require(
        grid.rangeCount > 0 && grid.depthCount > 0 && grid.rangeCount <= kMaxCells &&
            grid.depthCount <= kMaxCells / grid.rangeCount,
        "接收网格为空或超过 2097152 点"
    );
    Require(
        std::isfinite(grid.startRange) && std::isfinite(grid.endRange) && grid.startRange >= 0.0 &&
            grid.endRange >= grid.startRange && grid.endRange <= 10000000.0 &&
            (grid.rangeCount == 1 || grid.endRange > grid.startRange) && std::isfinite(grid.startDepth) &&
            std::isfinite(grid.endDepth) && grid.startDepth >= 0.0 && grid.endDepth >= grid.startDepth &&
            grid.endDepth <= 100000.0 && (grid.depthCount == 1 || grid.endDepth > grid.startDepth),
        "接收网格坐标无效"
    );
    const auto& solver = task.solver;
    if (const auto failure = InputContract::CheckParameters(solver)) {
        throw std::invalid_argument(failure->message);
    }
    Require(
        solver.rayCount >= 2 && solver.rayCount <= kMaxRays && std::isfinite(solver.minLaunchAngle) &&
            std::isfinite(solver.maxLaunchAngle) && solver.minLaunchAngle >= -180.0 && solver.maxLaunchAngle <= 180.0 &&
            solver.maxLaunchAngle > solver.minLaunchAngle && std::isfinite(solver.step) && solver.step >= 0.0 &&
            std::isfinite(solver.boxRange) && solver.boxRange > grid.endRange && solver.boxRange <= 10000000.0 &&
            std::isfinite(solver.boxDepth) && solver.boxDepth > 0.0 && solver.boxDepth <= 100000.0,
        "射线、步长或计算箱体参数无效"
    );
    const auto& environment = task.medium;
    const auto& sound = environment.soundSpeed;
    RequireAxis(sound.depth, 2);
    if (!sound.range.empty()) {
        RequireAxis(sound.range, 2);
        // 原完整二维 Quad 断面在最后采样点之外继续外推；轴仍必须能安全定位原点。
        Require(sound.range.front() <= 0.0 && sound.range.back() >= 0.0, "二维声速轴未包含原点");
    }
    Require(
        !sound.range.empty() || solver.soundSpeedInterpolation != SoundSpeedInterpolation::kQuadratic,
        "二维插值要求距离声速矩阵"
    );
    const auto columns = std::max<std::size_t>(1, sound.range.size());
    Require(
        columns <= kMaxCells / sound.depth.size() && sound.speed.size() == sound.depth.size() * columns,
        "声速矩阵与独立坐标轴不一致或超出容量"
    );
    for (const auto value : sound.speed) {
        Require(std::isfinite(value) && (!sound.range.empty() || value > 0.0), "声速矩阵含不可编码的无效值");
    }
    const auto& bathymetry = environment.bathymetry;
    if (bathymetry.range.empty()) {
        Require(bathymetry.waterDepth.size() == 1, "常量水深必须只有一个深度值");
    } else {
        RequireAxis(bathymetry.range, 2);
        Require(
            bathymetry.waterDepth.size() == bathymetry.range.size() && bathymetry.range.front() <= 0.0 &&
                bathymetry.range.back() >= 0.0 && (!sound.range.empty() || bathymetry.range.back() >= grid.endRange),
            "地形剖面维度或覆盖范围无效"
        );
    }
    for (const auto value : bathymetry.waterDepth) {
        Require(std::isfinite(value) && value >= 0.0 && value <= 100000.0, "地形剖面必须为有限非负水深");
    }
    Require(
        sound.depth.front() <= 0.0 &&
            (!sound.range.empty() ||
             (sound.depth.back() >= *std::max_element(bathymetry.waterDepth.begin(), bathymetry.waterDepth.end()) &&
              solver.boxDepth > grid.endDepth)),
        "声速深度轴未覆盖海水边界"
    );
    Require(!environment.bottomMaterials.empty(), "必须显式提供底质，不能使用隐式默认值");
    if (environment.bottomRange.empty()) {
        Require(environment.bottomMaterials.size() == 1, "常量底质只能有一组材料参数");
    } else {
        RequireAxis(environment.bottomRange, 2);
        Require(
            environment.bottomRange == bathymetry.range &&
                environment.bottomMaterials.size() == environment.bottomRange.size(),
            "首期底质剖面须与地形采样轴一一对应"
        );
    }
    for (const auto& material : environment.bottomMaterials) {
        Require(InputContract::IsValidMaterial(material), "显式半空间底质参数无效");
    }
    double sourceWaterDepthM = bathymetry.waterDepth.front();
    if (!bathymetry.range.empty()) {
        const auto found = std::lower_bound(bathymetry.range.begin(), bathymetry.range.end(), 0.0);
        const auto index = static_cast<std::size_t>(found - bathymetry.range.begin());
        if (*found == 0.0) {
            sourceWaterDepthM = bathymetry.waterDepth[index];
        } else {
            const double fraction =
                -bathymetry.range[index - 1] / (bathymetry.range[index] - bathymetry.range[index - 1]);
            sourceWaterDepthM = bathymetry.waterDepth[index - 1] +
                                fraction * (bathymetry.waterDepth[index] - bathymetry.waterDepth[index - 1]);
        }
    }
    if (const auto failure = InputContract::CheckSource(task.sourceDepth, sourceWaterDepthM, solver.verticalArray)) {
        throw std::invalid_argument(failure->message);
    }
}

inline std::size_t InputContract::Add(std::size_t first, std::size_t second)
{
    Require(second <= std::numeric_limits<std::size_t>::max() - first, "声场内存预留加法溢出");
    return first + second;
}
inline std::size_t InputContract::Multiply(std::size_t count, std::size_t bytes)
{
    Require(bytes == 0 || count <= std::numeric_limits<std::size_t>::max() / bytes, "声场内存预留乘法溢出");
    return count * bytes;
}
inline bool InputContract::ValidAxis(double start, double end, std::size_t count)
{
    return count > 0 && count <= kMaxAcousticCells && std::isfinite(start) && std::isfinite(end) && end >= start &&
           (count == 1 || end > start);
}
inline double InputContract::AxisValue(double start, double end, std::size_t count, std::size_t index)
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

inline FieldMode InputContract::EffectiveFieldMode(const SolverParameters& parameters) noexcept
{
    return parameters.verticalArray.enabled ? FieldMode::kCoherent : parameters.fieldMode;
}
inline std::optional<InputFailure> InputContract::CheckParameters(const SolverParameters& solver)
{
    const auto& array = solver.verticalArray;
    if (static_cast<unsigned>(solver.fieldMode) > 2 || static_cast<unsigned>(solver.beamType) > 6 ||
        static_cast<unsigned>(solver.beamWidth) > 4 || static_cast<unsigned>(solver.beamCurvature) > 2 ||
        static_cast<unsigned>(solver.soundSpeedInterpolation) > 4 ||
        static_cast<unsigned>(solver.surfaceBoundary) > 1 || static_cast<unsigned>(solver.bottomBoundary) > 2 ||
        static_cast<unsigned>(solver.absorptionModel) > 2 || static_cast<unsigned>(solver.attenuationUnit) > 5 ||
        solver.rayCount < 2 || solver.rayCount > kMaxRays || !std::isfinite(solver.minLaunchAngle) ||
        !std::isfinite(solver.maxLaunchAngle) || solver.minLaunchAngle < -180.0 || solver.maxLaunchAngle > 180.0 ||
        solver.minLaunchAngle >= solver.maxLaunchAngle || !std::isfinite(solver.step) || solver.step < 0.0 ||
        !std::isfinite(solver.boxRange) || solver.boxRange < 0.0 || !std::isfinite(solver.boxDepth) ||
        solver.boxDepth < 0.0 || !std::isfinite(array.elementSpacing) || array.elementSpacing <= 0.0 ||
        !std::isfinite(array.steeringAngle) || (array.phaseSign != -1 && array.phaseSign != 1) ||
        array.elementCount > kMaxElements || array.elementDepths.size() > kMaxElements ||
        (array.enabled && array.elementCount == 0 && array.elementDepths.empty()) ||
        !std::all_of(array.elementDepths.begin(), array.elementDepths.end(), [](double depth) {
            return std::isfinite(depth);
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
inline bool InputContract::IsValidMaterial(const BottomMaterial& material)
{
    return std::isfinite(material.compressionalSpeed) && material.compressionalSpeed > 0.0 &&
           std::isfinite(material.shearSpeed) && material.shearSpeed >= 0.0 && std::isfinite(material.density) &&
           material.density > 0.0 && std::isfinite(material.compressionalAttenuation) &&
           material.compressionalAttenuation >= 0.0 && std::isfinite(material.shearAttenuation) &&
           material.shearAttenuation >= 0.0;
}
inline std::optional<InputFailure> InputContract::CheckSource(
    double depthM, double waterDepthM, const VerticalArrayParameters& array
)
{
    try {
        // 原入口仅以源深 > 起点水深判定无传播；有限零水深允许 0/负源深由原 ray 安全终止。
        Require(
            std::isfinite(depthM) && std::isfinite(waterDepthM) && waterDepthM >= 0.0 && depthM <= waterDepthM,
            "声源落在有效海水边界之外"
        );
        Require(
            array.elementCount <= kMaxElements && array.elementDepths.size() <= kMaxElements &&
                std::isfinite(array.elementSpacing) && array.elementSpacing > 0.0 &&
                std::isfinite(array.steeringAngle) && (array.phaseSign == -1 || array.phaseSign == 1),
            "垂直阵配置含无效标量或超限"
        );
        for (const auto depth : array.elementDepths) {
            Require(std::isfinite(depth), "垂直阵显式深度含非有限值");
        }
        if (array.enabled) {
            const auto count = array.elementDepths.empty() ? array.elementCount : array.elementDepths.size();
            Require(
                count >= 1 && count <= kMaxElements && std::isfinite(array.elementSpacing) &&
                    array.elementSpacing > 0.0 && std::isfinite(array.steeringAngle) &&
                    (array.phaseSign == -1 || array.phaseSign == 1),
                "垂直阵参数无效"
            );
            for (std::size_t index = 0; index < count; ++index) {
                const auto depth = SourceElementDepth(depthM, array, index);
                // 原阵列允许有限阵元跨越水域边界；相应 ray 终止，其他阵元仍参与相干场。
                Require(std::isfinite(depth), "垂直阵阵元计算产生非有限坐标");
            }
        }
        return std::nullopt;
    } catch (const std::invalid_argument& failure) {
        return InputFailure{failure.what()};
    }
}
inline std::vector<double> InputContract::Axis(double start, double end, std::size_t count)
{
    Require(ValidAxis(start, end, count), "实际坐标轴参数无效");
    std::vector<double> axis(count);
    for (std::size_t index = 0; index < count; ++index) {
        axis[index] = AxisValue(start, end, count, index);
    }
    return axis;
}
inline bool InputContract::MatchesAxis(const std::vector<double>& axis, double start, double end, std::size_t count)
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
inline double InputContract::SourceElementDepth(
    double sourceDepth, const VerticalArrayParameters& array, std::size_t index
)
{
    if (!array.elementDepths.empty()) {
        Require(index < array.elementDepths.size(), "显式阵元索引越界");
        return array.elementDepths[index];
    }
    Require(array.elementCount > 0 && index < array.elementCount, "生成阵元索引越界");
    const double centerIndex = 0.5 * static_cast<double>(array.elementCount - 1);
    const double offset = (static_cast<double>(index) - centerIndex) * array.elementSpacing;
    return sourceDepth + offset;
}

inline InputContract InputContract::NormalizeParameters(
    const SolverParameters& requested, const ReceiverGrid& grid, bool twoDimensionalSound
)
{
    InputContract effective;
    effective.fieldMode = InputContract::EffectiveFieldMode(requested);
    effective.soundSpeedInterpolation = requested.soundSpeedInterpolation;
    effective.boxRange = static_cast<float>(requested.boxRange / 1000.0) * 1000.0;
    effective.boxDepth = static_cast<float>(requested.boxDepth);
    effective.step = static_cast<float>(requested.step);
    effective.minLaunchAngle = static_cast<float>(requested.minLaunchAngle);
    effective.maxLaunchAngle = static_cast<float>(requested.maxLaunchAngle);
    effective.automaticStep = std::abs(effective.step) < 1e-6;
    if (effective.automaticStep) {
        const double lastDepth = grid.depthCount == 1 ? grid.startDepth : grid.endDepth;
        effective.step = lastDepth / 10.0f;
        Require(effective.step > 0.0, "自动步长要求接收深度终点大于海面");
    }
    if (twoDimensionalSound) {
        effective.soundSpeedInterpolation = SoundSpeedInterpolation::kQuadratic;
    }
    Require(
        std::isfinite(effective.step) && effective.step > 0.0 && std::isfinite(static_cast<float>(effective.step)) &&
            effective.maxLaunchAngle > effective.minLaunchAngle && effective.boxRange > grid.endRange &&
            effective.boxDepth > 0.0 && (twoDimensionalSound || effective.boxDepth > grid.endDepth),
        "原核浮点量化后步长、发射角或传播箱体不再有效"
    );
    return effective;
}

inline void InputContract::ApplyTo(SolverParameters& parameters) const noexcept
{
    parameters.fieldMode = fieldMode;
    parameters.boxRange = boxRange;
    parameters.boxDepth = boxDepth;
    parameters.step = step;
    parameters.minLaunchAngle = minLaunchAngle;
    parameters.maxLaunchAngle = maxLaunchAngle;
    parameters.soundSpeedInterpolation = soundSpeedInterpolation;
}
inline std::optional<std::size_t> InputContract::ResultBytes(const ReceiverGrid& grid)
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
inline std::variant<InputContract, InputFailure> InputContract::Check(const SectionInput& input)
{
    try {
        ValidateInput(input);
        return NormalizeParameters(input.solver, input.grid, !input.medium.soundSpeed.range.empty());
    } catch (const std::invalid_argument& failure) {
        return InputFailure{failure.what()};
    }
}

enum class PreparationCode
{
    kInvalidInput,
    kDataError,
    kCapacity
};
struct PreparationFailure
{
    PreparationCode code;
    std::string message;
};
struct PreparedSection
{
    SectionInput input;
    PreparationRecord preparation;
    InputContract effective;

    /** @brief 当前逻辑环境数组字节数，不包含编码、网络和来源预留。 */
    std::size_t EnvironmentBytes() const
    {
        const auto& medium = input.medium;
        return sizeof(double) *
                   (medium.soundSpeed.speed.size() + medium.soundSpeed.depth.size() + medium.soundSpeed.range.size() +
                    medium.bathymetry.range.size() + medium.bathymetry.waterDepth.size() + medium.bottomRange.size()) +
               sizeof(BottomMaterial) * medium.bottomMaterials.size();
    }
};

/** @brief 单方位物理准备参数；米、Hz、度，不包含工况计划、文件读取或任务身份。 */
struct SectionPreparationParameters
{
    double frequency = 0.0;            ///< 单位：Hz。
    std::vector<double> sourceDepths;  ///< 单位：m。
    double maxRange = 0.0;             ///< 单位：m。
    double rangeStep = 0.0;            ///< 单位：m。
    double depthStep = 0.0;            ///< 单位：m。
    SolverParameters solver;
    std::vector<double> bottomRange;  ///< 单位：m。
    std::vector<BottomMaterial> bottomMaterials;
    std::optional<SoundSpeedObservation> observation;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_ACOUSTIC_TYPES_H_REFERENCE_V1

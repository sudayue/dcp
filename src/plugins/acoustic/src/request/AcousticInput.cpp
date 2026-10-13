#include "AcousticInput.h"

#include <array>
#include <cmath>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <utility>

#include <nlohmann/json.hpp>

#include "acoustic_protocol/AcousticProtocol.h"

namespace dcp::acoustic_plugin {
namespace {
using Json = nlohmann::json;
struct MissingTaskPath
{
};
const Json& TaskAt(const Json& object, const char* name)
{
    if (!object.is_object() || !object.contains(name)) {
        throw MissingTaskPath{};
    }
    return object.at(name);
}
std::string Text(const Json& value)
{
    if (value.is_string()) {
        return value.get<std::string>();
    }
    if (value.is_structured()) {
        return {};  // 原ptree节点有子节点但没有节点值；字符串选项按原后续默认处理。
    }
    return value.dump();
}
double Number(const Json& value)
{
    double number = 0.0;
    if (value.is_number()) {
        number = value.get<double>();
    } else if (value.is_string()) {
        std::istringstream stream(value.get<std::string>());
        stream.imbue(std::locale::classic());
        if (!(stream >> number)) {
            throw std::invalid_argument("原任务数值字符串不可转换");
        }
        stream >> std::ws;
        if (!stream.eof()) {
            throw std::invalid_argument("原任务数值字符串含未消费内容");
        }
    } else {
        throw std::invalid_argument("原任务数值字段不可转换");
    }
    if (!std::isfinite(number)) {
        throw std::invalid_argument("原任务数值非有限，不能安全执行");
    }
    return number;
}
template <typename TInteger>
TInteger Integer(const Json& value)
{
    std::istringstream stream(Text(value));
    stream.imbue(std::locale::classic());
    TInteger number = 0;
    if (!(stream >> number)) {
        throw std::invalid_argument("原任务整数不可转换或超出实际表示范围");
    }
    stream >> std::ws;
    if (!stream.eof()) {
        throw std::invalid_argument("原任务整数字符串含未消费内容");
    }
    return number;
}
template <typename TInteger>
TInteger DefaultedInteger(const Json& object, const char* name, TInteger fallback)
{
    if (!object.is_object() || !object.contains(name)) {
        return fallback;
    }
    try {
        return Integer<TInteger>(object.at(name));
    } catch (const std::invalid_argument&) {
        // 原ptree.get(path,default)转换失败同样取缺省，不是必要路径的整组回退。
        return fallback;
    }
}
double DefaultedNumber(const Json& object, const char* name, double fallback)
{
    if (!object.is_object() || !object.contains(name)) {
        return fallback;
    }
    try {
        return Number(object.at(name));
    } catch (const std::invalid_argument&) {
        return fallback;
    }
}
std::vector<double> Numbers(const Json& values)
{
    if (!values.is_array()) {
        throw std::invalid_argument("原任务数组字段必须为数组");
    }
    std::vector<double> result;
    result.reserve(values.size());
    for (const auto& value : values) {
        result.push_back(Number(value));
    }
    return result;
}
acoustic::AttenuationUnit Unit(const std::string& value)
{
    using acoustic::AttenuationUnit;
    constexpr std::array choices{
        std::pair{"dB/m/kHz", AttenuationUnit::kDbPerMeterKilohertz},
        std::pair{"Params_Lose", AttenuationUnit::kParameterLoss}, std::pair{"dB/m", AttenuationUnit::kDbPerMeter},
        std::pair{"Nepers/m", AttenuationUnit::kNepersPerMeter},
        std::pair{"Quality_Factor", AttenuationUnit::kQualityFactor}
    };
    for (const auto& [name, unit] : choices) {
        if (value == name) {
            return unit;
        }
    }
    // 原json_to_SSP的未知单位也明确回退dB/lambda，不以新的严格枚举拒绝原输入。
    return AttenuationUnit::kDbPerWavelength;
}
AcousticTaskParameters DefaultTask()
{
    AcousticTaskParameters task;
    task.solver.absorptionModel = acoustic::AbsorptionModel::kThorp;
    task.solver.settings.beamType = acoustic::BeamType::kGaussianCartesian;
    task.solver.settings.rayCount = 301;
    task.solver.settings.minLaunchAngle = -89.0 + 0.1;
    task.solver.settings.maxLaunchAngle = 89.0 - 0.1;
    task.solver.settings.soundSpeedInterpolation = acoustic::SoundSpeedInterpolation::kQuadratic;
    return task;
}
AcousticTaskParameters Parameters(const Json& root, bool needsObservation)
{
    auto task = DefaultTask();
    try {
        const auto& block = TaskAt(root, "AcousticParamsData");
        // 顺序与JsonPro一致。较早字段的bad_data不能被后续缺路径掩盖成整组默认。
        task.modelCode = DefaultedInteger<std::uint32_t>(block, "modelCode", 14);
        task.solver.attenuationUnit = Unit(Text(TaskAt(block, "attnUnit")));
        const auto absorption = Text(TaskAt(block, "attn"));
        // 原 CalTL 仅覆盖 Thorp/Franc_Garr，其余文本保留声速参数的 Thorp 初始化。
        task.solver.absorptionModel = acoustic::AbsorptionModel::kThorp;
        if (absorption == "Thorp") {
            task.solver.absorptionModel = acoustic::AbsorptionModel::kThorp;
        } else if (absorption == "Franc_Garr") {
            task.solver.absorptionModel = acoustic::AbsorptionModel::kFrancoisGarrison;
        }
        const auto surface = Text(TaskAt(block, "surfaceType"));
        task.solver.surfaceBoundary = acoustic::SurfaceBoundary::kVacuum;
        if (surface == "rigid") {
            task.solver.surfaceBoundary = acoustic::SurfaceBoundary::kRigid;
        }
        const auto bottom = Text(TaskAt(block, "bottomType"));
        task.solver.bottomBoundary = acoustic::BottomBoundary::kHalfSpace;
        if (bottom == "vacuum") {
            task.solver.bottomBoundary = acoustic::BottomBoundary::kVacuum;
        } else if (bottom == "rigid") {
            task.solver.bottomBoundary = acoustic::BottomBoundary::kRigid;
        }
        task.solver.settings.minLaunchAngle = Number(TaskAt(block, "anglesStart")) + 0.1;
        task.solver.settings.maxLaunchAngle = Number(TaskAt(block, "anglesEnd")) - 0.1;
        task.solver.settings.step = Number(TaskAt(block, "deltas"));
        const auto rays = Integer<int>(TaskAt(block, "anglesNumRays"));
        if (rays < 0) {
            throw std::invalid_argument("原任务负声线数不能安全形成数组");
        }
        task.solver.settings.rayCount = static_cast<std::size_t>(rays);
        task.runType = Text(TaskAt(block, "runType"));
        task.solver.settings.fieldMode = acoustic::FieldMode::kIncoherent;
        if (task.runType == "Coherent") {
            task.solver.settings.fieldMode = acoustic::FieldMode::kCoherent;
        } else if (task.runType == "SemiCoherent") {
            task.solver.settings.fieldMode = acoustic::FieldMode::kSemiCoherent;
        }
        const auto beam = Text(TaskAt(block, "beamType"));
        task.solver.settings.beamType = acoustic::BeamType::kGeometricCartesian;
        if (beam == "B") {
            task.solver.settings.beamType = acoustic::BeamType::kGaussianCartesian;
        } else if (beam == "SGB") {
            task.solver.settings.beamType = acoustic::BeamType::kGaussianSimple;
        } else if (beam == "C") {
            task.solver.settings.beamType = acoustic::BeamType::kCervenyCartesian;
        }
    } catch (const MissingTaskPath&) {
        task = DefaultTask();
    }
    // 两个原JsonPro函数独立解析；参数整组默认不吞掉acoustics的实际选择。
    try {
        const auto& block = TaskAt(root, "acoustics");
        task.dataOriginType = static_cast<int>(Integer<std::uint32_t>(TaskAt(block, "dataOrigionType")));
        task.arrayMode = DefaultedInteger<std::uint32_t>(block, "arraymode", 0);
        task.arrayAngle = DefaultedNumber(block, "arrayangle", 0.0);
    } catch (const MissingTaskPath&) {
        task.dataOriginType = -1;
    }
    if (task.dataOriginType == 7) {
        try {
            const auto& block = TaskAt(root, "ObsDataParam");
            acoustic::SoundSpeedObservation observation;
            observation.rangeScale = Number(TaskAt(block, "l")) * 1000.0;
            observation.beta = Number(TaskAt(block, "beta"));
            const auto length = Integer<int>(TaskAt(block, "lengthObs"));
            observation.speed = Numbers(TaskAt(block, "cObs"));
            observation.depth = Numbers(TaskAt(block, "zObs"));
            if (needsObservation && (length <= 0 || static_cast<std::size_t>(length) != observation.depth.size() ||
                                     observation.depth.size() != observation.speed.size())) {
                throw std::invalid_argument("原观测长度与声速/深度数组不一致，不能安全借用原数组");
            }
            task.observation = std::move(observation);
        } catch (const MissingTaskPath&) {
            if (needsObservation) {
                throw;
            }
            // 原单角色不传pObs；缺少观测路径不能使未使用该数据的分支失败。
        }
    }
    return task;
}
std::string Path(const Json& object, const char* name)
{
    const auto& value = object.at(name);
    if (!value.is_string()) {
        throw std::invalid_argument("计划文件选择必须为字符串");
    }
    auto path = value.get<std::string>();
    if (path.find('\0') != std::string::npos) {
        throw std::invalid_argument("计划文件选择包含零字符，不能安全读取");
    }
    return path;
}
struct NormalizedInput
{
    AcousticSourceFiles sourceFiles;
    AcousticPropagation propagation;
    AcousticTaskParameters taskParameters;
    std::vector<AcousticCase> cases;
    std::string taskJson;
};
NormalizedInput Normalize(const Json& plan, const Json& task, std::string taskJson)
{
    NormalizedInput input;
    input.taskJson = std::move(taskJson);
    const auto& files = plan.at("sourceFiles");
    input.sourceFiles = {
        Path(files, "bathymetryFilePath"), Path(files, "soundSpeedFilePath"), Path(files, "sedimentFilePath")
    };
    const auto& propagation = plan.at("propagation");
    auto& target = input.propagation;
    target.acType = Integer<int>(propagation.at("acType"));
    target.calMonth = Integer<std::size_t>(propagation.at("calMonth"));
    target.directions = Numbers(propagation.at("directions"));
    target.calRange = Number(propagation.at("calRange"));
    target.rangeResolution = Number(propagation.at("rangeResolution"));
    target.depthResolution = Number(propagation.at("depthResolution"));
    if (target.directions.empty() || target.calRange < 5.0 || target.rangeResolution <= 0.0 ||
        target.depthResolution <= 0.0 || !std::isfinite(target.calRange * 1000.0) ||
        !std::isfinite(target.rangeResolution * 1000.0)) {
        throw std::invalid_argument("原传播月份、方向、范围或步长无效；原入口要求至少5公里");
    }
    const auto& cases = plan.at("cases");
    if (!cases.is_array() || cases.empty()) {
        throw std::invalid_argument("声学计划必须含有序工况");
    }
    input.cases.reserve(cases.size());
    bool needsObservation = false;
    for (std::size_t index = 0; index < cases.size(); ++index) {
        const auto& item = cases[index];
        auto value = AcousticCase::Create(
            index, Number(item.at("longitude")), Number(item.at("latitude")), Number(item.at("frequency")),
            Number(item.at("sonarDepth")), Number(item.at("targetDepth")), Integer<int>(item.at("calType"))
        );
        if (const auto* failure = std::get_if<acoustic::InputFailure>(&value)) {
            throw std::invalid_argument(failure->message);
        }
        input.cases.push_back(std::get<AcousticCase>(std::move(value)));
        needsObservation = needsObservation || input.cases.back().CalType() == 4 || input.cases.back().CalType() == 5;
    }
    input.taskParameters = Parameters(task, needsObservation);
    return input;
}
}  // namespace

AcousticInput::AcousticInput(
    AcousticSourceFiles sourceFiles, AcousticPropagation propagation, AcousticTaskParameters taskParameters,
    std::vector<AcousticCase> cases, std::string taskJson
)
    : m_sourceFiles(std::move(sourceFiles))
    , m_propagation(std::move(propagation))
    , m_taskParameters(std::move(taskParameters))
    , m_cases(std::move(cases))
    , m_taskJson(std::move(taskJson))
{
}

std::variant<AcousticInput, acoustic::InputFailure> AcousticInput::Create(
    std::string_view planJson, std::string_view taskJson
)
{
    try {
        if (planJson.empty() || taskJson.empty() || planJson.size() > acoustic::kMaxCalculationRequestBytes ||
            taskJson.size() > acoustic::kMaxCalculationRequestBytes - planJson.size()) {
            return acoustic::InputFailure{"声学计划与原任务正文为空或超过输入字节预算"};
        }
        auto input = Normalize(Json::parse(planJson), Json::parse(taskJson), std::string(taskJson));
        return AcousticInput(
            std::move(input.sourceFiles), std::move(input.propagation), std::move(input.taskParameters),
            std::move(input.cases), std::move(input.taskJson)
        );
    } catch (const MissingTaskPath&) {
        return acoustic::InputFailure{"原观测缺少必要路径；原未初始化数组不能安全继续"};
    } catch (const std::exception& failure) {
        return acoustic::InputFailure{"原声学计划/任务规范化失败：" + std::string(failure.what())};
    }
}

std::variant<AcousticInput, acoustic::InputFailure> AcousticInput::Create(std::string_view requestJson)
{
    try {
        if (requestJson.empty() || requestJson.size() > acoustic::kMaxCalculationRequestBytes) {
            return acoustic::InputFailure{"声学根JSON为空或超过16MiB"};
        }
        const auto root = Json::parse(requestJson);
        if (!root.is_object() || root.size() != 2 || !root.contains("plan") || !root.contains("task") ||
            !root.at("plan").is_object() || !root.at("task").is_object()) {
            return acoustic::InputFailure{"声学根JSON必须仅含plan和task对象"};
        }
        const auto& task = root.at("task");
        auto input = Normalize(root.at("plan"), task, task.dump());
        return AcousticInput(
            std::move(input.sourceFiles), std::move(input.propagation), std::move(input.taskParameters),
            std::move(input.cases), std::move(input.taskJson)
        );
    } catch (const MissingTaskPath&) {
        return acoustic::InputFailure{"原观测缺少必要路径；原未初始化数组不能安全继续"};
    } catch (const std::exception& failure) {
        return acoustic::InputFailure{"原声学计划/任务规范化失败：" + std::string(failure.what())};
    }
}
}  // namespace dcp::acoustic_plugin

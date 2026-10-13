
#include "CalculationJson.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "calculation/CalculationPlan.h"

namespace dcp::acoustic_plugin {
using acoustic::AbsorptionModel;
using acoustic::BeamCurvature;
using acoustic::BeamType;
using acoustic::BeamWidth;
using acoustic::BottomBoundary;
using acoustic::BottomMaterial;
using acoustic::FieldMode;
using acoustic::InputContract;
using acoustic::InputFailure;
using acoustic::kMaxCalculationRequestBytes;
using acoustic::SolverParameters;
using acoustic::SoundSpeedInterpolation;
using acoustic::SoundSpeedObservation;
using acoustic::SurfaceBoundary;
using acoustic::VerticalArrayParameters;

namespace {
using Json = nlohmann::json;
void Keys(const Json& object, std::initializer_list<std::string_view> allowed)
{
    if (!object.is_object()) {
        throw std::invalid_argument("声学请求字段必须为对象");
    }
    for (auto entry = object.begin(); entry != object.end(); ++entry) {
        if (std::find(allowed.begin(), allowed.end(), entry.key()) == allowed.end()) {
            throw std::invalid_argument("声学请求包含未知字段：" + entry.key());
        }
    }
}
double Number(const Json& value)
{
    if (!value.is_number()) {
        throw std::invalid_argument("声学数值字段类型错误");
    }
    const auto number = value.get<double>();
    if (!std::isfinite(number)) {
        throw std::invalid_argument("声学数值字段必须有限");
    }
    return number;
}
std::size_t Count(const Json& value, std::size_t maximum)
{
    if (!value.is_number_integer() || (value.is_number_integer() && value.get<long double>() < 0)) {
        throw std::invalid_argument("声学数量/时间索引必须为非负整数");
    }
    const auto count = value.get<std::uint64_t>();
    if (count > maximum) {
        throw std::invalid_argument("声学数量/时间索引超限");
    }
    return static_cast<std::size_t>(count);
}
std::vector<double> Numbers(const Json& value, std::size_t maximum)
{
    if (!value.is_array() || value.size() > maximum) {
        throw std::invalid_argument("声学数组类型错误或超限");
    }
    std::vector<double> values;
    values.reserve(value.size());
    for (const auto& entry : value) {
        values.push_back(Number(entry));
    }
    return values;
}
template <typename TEnum>
TEnum Enum(const Json& value, std::initializer_list<std::pair<std::string_view, TEnum>> choices)
{
    if (!value.is_string()) {
        throw std::invalid_argument("声学枚举必须采用合同名称");
    }
    const auto& name = value.get_ref<const std::string&>();
    for (const auto& [candidate, enumeration] : choices) {
        if (candidate == name) {
            return enumeration;
        }
    }
    throw std::invalid_argument("声学枚举名称未知：" + name);
}
void OptionalNumber(const Json& object, const char* name, double& value)
{
    if (object.contains(name)) {
        value = Number(object.at(name));
    }
}
void OptionalBool(const Json& object, const char* name, bool& value)
{
    if (object.contains(name)) {
        if (!object.at(name).is_boolean()) {
            throw std::invalid_argument("声学布尔字段类型错误");
        }
        value = object.at(name).get<bool>();
    }
}
VerticalArrayParameters VerticalArray(const Json& object)
{
    Keys(
        object, {"enabled", "element_count", "element_spacing", "element_depths", "steering_angle", "normalize_power",
                 "phase_sign"}
    );
    VerticalArrayParameters array;
    OptionalBool(object, "enabled", array.enabled);
    if (object.contains("element_count")) {
        array.elementCount = Count(object.at("element_count"), 65536);
    }
    OptionalNumber(object, "element_spacing", array.elementSpacing);
    if (object.contains("element_depths")) {
        array.elementDepths = Numbers(object.at("element_depths"), 65536);
    }
    OptionalNumber(object, "steering_angle", array.steeringAngle);
    OptionalBool(object, "normalize_power", array.normalizePower);
    if (object.contains("phase_sign")) {
        if (!object.at("phase_sign").is_number_integer()) {
            throw std::invalid_argument("phase_sign必须为整数");
        }
        array.phaseSign = object.at("phase_sign").get<int>();
    }
    return array;
}
SolverParameters Solver(const Json& object)
{
    Keys(
        object, {"field_mode", "beam_type", "beam_width", "beam_curvature", "beam_shift", "sound_speed_interpolation",
                 "surface_boundary", "bottom_boundary", "absorption_model", "ray_count", "min_launch_angle",
                 "max_launch_angle", "step", "box_range", "box_depth", "vertical_array"}
    );
    SolverParameters solver;
    if (object.contains("field_mode")) {
        solver.fieldMode = Enum<FieldMode>(
            object.at("field_mode"), {{"Incoherent", FieldMode::kIncoherent},
                                      {"Coherent", FieldMode::kCoherent},
                                      {"SemiCoherent", FieldMode::kSemiCoherent}}
        );
    }
    if (object.contains("beam_type")) {
        solver.beamType = Enum<BeamType>(
            object.at("beam_type"), {{"GeometricCartesian", BeamType::kGeometricCartesian},
                                     {"GeometricRayCentered", BeamType::kGeometricRayCentered},
                                     {"GaussianCartesian", BeamType::kGaussianCartesian},
                                     {"GaussianRayCentered", BeamType::kGaussianRayCentered},
                                     {"GaussianSimple", BeamType::kGaussianSimple},
                                     {"CervenyCartesian", BeamType::kCervenyCartesian},
                                     {"CervenyRayCentered", BeamType::kCervenyRayCentered}}
        );
    }
    if (object.contains("beam_width")) {
        solver.beamWidth = Enum<BeamWidth>(
            object.at("beam_width"), {{"Minimum", BeamWidth::kMinimum},
                                      {"SpaceFilling", BeamWidth::kSpaceFilling},
                                      {"Wkb", BeamWidth::kWkb},
                                      {"Cerveny", BeamWidth::kCerveny},
                                      {"None", BeamWidth::kNone}}
        );
    }
    if (object.contains("beam_curvature")) {
        solver.beamCurvature = Enum<BeamCurvature>(
            object.at("beam_curvature"),
            {{"Single", BeamCurvature::kSingle}, {"Double", BeamCurvature::kDouble}, {"Zero", BeamCurvature::kZero}}
        );
    }
    OptionalBool(object, "beam_shift", solver.beamShift);
    if (object.contains("sound_speed_interpolation")) {
        solver.soundSpeedInterpolation = Enum<SoundSpeedInterpolation>(
            object.at("sound_speed_interpolation"), {{"Linear", SoundSpeedInterpolation::kLinear},
                                                     {"N2Linear", SoundSpeedInterpolation::kN2Linear},
                                                     {"Pchip", SoundSpeedInterpolation::kPchip},
                                                     {"Cubic", SoundSpeedInterpolation::kCubic},
                                                     {"Quadratic", SoundSpeedInterpolation::kQuadratic}}
        );
    }
    if (object.contains("surface_boundary")) {
        solver.surfaceBoundary = Enum<SurfaceBoundary>(
            object.at("surface_boundary"), {{"Vacuum", SurfaceBoundary::kVacuum}, {"Rigid", SurfaceBoundary::kRigid}}
        );
    }
    if (object.contains("bottom_boundary")) {
        solver.bottomBoundary = Enum<BottomBoundary>(
            object.at("bottom_boundary"), {{"HalfSpace", BottomBoundary::kHalfSpace},
                                           {"Vacuum", BottomBoundary::kVacuum},
                                           {"Rigid", BottomBoundary::kRigid}}
        );
    }
    if (object.contains("absorption_model")) {
        solver.absorptionModel = Enum<AbsorptionModel>(
            object.at("absorption_model"), {{"None", AbsorptionModel::kNone},
                                            {"Thorp", AbsorptionModel::kThorp},
                                            {"FrancoisGarrison", AbsorptionModel::kFrancoisGarrison}}
        );
    }
    if (object.contains("ray_count")) {
        solver.rayCount = Count(object.at("ray_count"), 1000000);
    }
    OptionalNumber(object, "min_launch_angle", solver.minLaunchAngle);
    OptionalNumber(object, "max_launch_angle", solver.maxLaunchAngle);
    OptionalNumber(object, "step", solver.step);
    OptionalNumber(object, "box_range", solver.boxRange);
    OptionalNumber(object, "box_depth", solver.boxDepth);
    if (object.contains("vertical_array")) {
        solver.verticalArray = VerticalArray(object.at("vertical_array"));
    }
    return solver;
}
SourceConfiguration Sources(const Json& object)
{
    if (!object.is_object() || !object.contains("mode") || !object.at("mode").is_string()) {
        throw std::invalid_argument("sources必须明确选择Single/ACT/MIX");
    }
    const auto mode = object.at("mode").get<std::string>();
    if (mode == "Single") {
        Keys(object, {"mode", "source_depth"});
        return SingleSource{Number(object.at("source_depth"))};
    }
    Keys(object, {"mode", "transmit_depth", "receive_depth"});
    const auto transmit = Number(object.at("transmit_depth"));
    const auto receive = Number(object.at("receive_depth"));
    if (mode == "ACT") {
        return ActSources{transmit, receive};
    }
    if (mode == "MIX") {
        return MixSources{transmit, receive};
    }
    throw std::invalid_argument("sources.mode必须为Single/ACT/MIX");
}
DatasetChoice Dataset(const Json& object)
{
    Keys(object, {"dataset_id", "time_index"});
    if (!object.at("dataset_id").is_string()) {
        throw std::invalid_argument("数据集ID类型错误");
    }
    auto id = object.at("dataset_id").get<std::string>();
    if (id.empty() || id.size() > 128 || std::any_of(id.begin(), id.end(), [](unsigned char value) {
            return value <= 32 || value == 127 || value == '/' || value == '\\';
        })) {
        throw std::invalid_argument("数据集ID为空、过长或包含路径/控制字符");
    }
    const auto index = object.contains("time_index") ? Count(object.at("time_index"), 1000000000) : 0;
    return {std::move(id), index};
}
BottomMaterial Material(const Json& object)
{
    Keys(object, {"compressional_speed", "compressional_attenuation", "shear_speed", "shear_attenuation", "density"});
    BottomMaterial material{
        Number(object.at("compressional_speed")), Number(object.at("compressional_attenuation")),
        Number(object.at("shear_speed")), Number(object.at("shear_attenuation")), Number(object.at("density"))
    };
    if (!InputContract::IsValidMaterial(material)) {
        throw std::invalid_argument("显式底质材料值无效");
    }
    return material;
}
SoundSpeedObservation Observation(const Json& object)
{
    Keys(object, {"depth", "speed", "range_scale", "beta"});
    SoundSpeedObservation observation{
        Numbers(object.at("depth"), 65536), Numbers(object.at("speed"), 65536), Number(object.at("range_scale")), 1.0
    };
    OptionalNumber(object, "beta", observation.beta);
    if (observation.depth.empty() || observation.depth.size() != observation.speed.size() ||
        observation.rangeScale <= 0.0) {
        throw std::invalid_argument("观测维度或范围无效");
    }
    for (std::size_t index = 0; index < observation.depth.size(); ++index) {
        if (observation.depth[index] < 0 || observation.speed[index] <= 0 || observation.speed[index] > 20000 ||
            (index != 0 && observation.depth[index] <= observation.depth[index - 1])) {
            throw std::invalid_argument("观测深度或声速无效");
        }
    }
    return observation;
}
}  // namespace
std::variant<CalculationRequest, InputFailure> DecodeCalculationRequest(std::string_view bytes)
{
    try {
        if (bytes.empty() || bytes.size() > kMaxCalculationRequestBytes) {
            return InputFailure{"完整声学JSON为空或超过16MiB"};
        }
        const auto root = Json::parse(bytes, [](int depth, Json::parse_event_t, Json&) {
            if (depth > 16) {
                throw std::invalid_argument("声学JSON对象嵌套超过16层");
            }
            return true;
        });
        Keys(
            root, {"longitude", "latitude", "frequency", "bearings", "sources", "max_range", "range_step", "depth_step",
                   "solver", "environment"}
        );
        CalculationRequest request;
        auto& parameters = request.calculation;
        parameters.longitude = Number(root.at("longitude"));
        parameters.latitude = Number(root.at("latitude"));
        parameters.frequency = Number(root.at("frequency"));
        parameters.bearings = Numbers(root.at("bearings"), 1023);
        parameters.sources = Sources(root.at("sources"));
        parameters.maxRange = Number(root.at("max_range"));
        parameters.rangeStep = Number(root.at("range_step"));
        parameters.depthStep = Number(root.at("depth_step"));
        if (root.contains("solver")) {
            parameters.solver = Solver(root.at("solver"));
        }
        auto plan = PlanCalculation(parameters);
        if (auto* failure = std::get_if<InputFailure>(&plan)) {
            return std::move(*failure);
        }
        if (std::get<CalculationPlan>(plan).TaskCount() >= 1024) {
            return InputFailure{"每根任务数包含根，声学断面任务必须少于1024"};
        }
        const auto& environment = root.at("environment");
        Keys(environment, {"sound_speed", "bathymetry", "bottom_range", "bottom_materials", "observation"});
        request.soundSpeed = Dataset(environment.at("sound_speed"));
        request.bathymetry = Dataset(environment.at("bathymetry"));
        request.bottomRange = Numbers(environment.at("bottom_range"), 65536);
        const auto& materials = environment.at("bottom_materials");
        if (!materials.is_array() || materials.empty() || materials.size() > 65536) {
            return InputFailure{"必须提供有界显式底质材料"};
        }
        request.bottomMaterials.reserve(materials.size());
        for (const auto& material : materials) {
            request.bottomMaterials.push_back(Material(material));
        }
        if (environment.contains("observation")) {
            request.observation = Observation(environment.at("observation"));
        }
        return request;
    } catch (const std::exception& error) {
        return InputFailure{"完整声学请求无效：" + std::string(error.what())};
    } catch (...) {
        return InputFailure{"完整声学请求解析发生未知异常"};
    }
}
}  // namespace dcp::acoustic_plugin

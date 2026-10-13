#include <algorithm>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "acoustic/Acoustic.h"
#include "acoustic_protocol/AcousticProtocol.h"

namespace {
using namespace dcp::acoustic;
using Json = nlohmann::json;

const std::map<std::string, AttenuationUnit> kUnits{
    {"dB/lambda", AttenuationUnit::kDbPerWavelength}, {"dB/m/kHz", AttenuationUnit::kDbPerMeterKilohertz},
    {"Params_Lose", AttenuationUnit::kParameterLoss}, {"dB/m", AttenuationUnit::kDbPerMeter},
    {"Nepers/m", AttenuationUnit::kNepersPerMeter},   {"Quality_Factor", AttenuationUnit::kQualityFactor}
};

void Require(bool condition, const char* message)
{
    if (!condition) {
        throw std::invalid_argument(message);
    }
}

void RequireConstant(const Json& array, std::size_t count, double value)
{
    Require(array.is_array() && array.size() == count, "原物理数组形状不一致");
    for (const auto& entry : array) {
        Require(entry.get<double>() == value, "原物理输入包含本次直接无吸收对照未覆盖的水体材料值");
    }
}

SectionInput ReadInput(const Json& value)
{
    Require(value.at("NMedia").get<int>() == 1 && !value.at("is_Velocity").get<bool>(), "直接参考需要单介质声压输入");
    Require(value.at("SrcDepth").size() == 1, "直接参考需要一个实际声源");
    Require(!value.at("TxVerticalArray").at("Enable").get<bool>(), "直接参考不包含阵列合成");
    const auto& sound = value.at("SSP");
    Require(!sound.at("Thorp").get<bool>() && !sound.at("Franc_Garr").get<bool>(), "直接参考必须显式关闭两种附加吸收");
    Require(value.at("RunType") == "Incoherent" && value.at("BeamType") == "B", "直接参考需要原非相干高斯笛卡尔波束");
    Require(sound.at("interpType") == "Quad", "直接参考需要完整二维声速断面");
    SectionInput input;
    input.frequency = value.at("freq").get<double>();
    input.sourceDepth = value.at("SrcDepth").at(0).get<double>();
    const auto& ranges = value.at("RecvRange");
    const auto& depths = value.at("RecvDepth");
    input.grid = {ranges.at("Start").get<double>(),    ranges.at("End").get<double>(),
                  ranges.at("NRr").get<std::size_t>(), depths.at("Start").get<double>(),
                  depths.at("End").get<double>(),      depths.at("NRz").get<std::size_t>()};
    input.solver.settings.fieldMode = FieldMode::kIncoherent;
    input.solver.settings.beamType = BeamType::kGaussianCartesian;
    input.solver.settings.soundSpeedInterpolation = SoundSpeedInterpolation::kQuadratic;
    input.solver.absorptionModel = AbsorptionModel::kNone;
    input.solver.attenuationUnit = kUnits.at(sound.at("AttnUnit").get<std::string>());
    input.solver.settings.step = value.at("deltas").get<double>();
    input.solver.settings.boxRange = value.at("Box").at("r").get<double>() * 1000.0;
    input.solver.settings.boxDepth = value.at("Box").at("z").get<double>();
    input.solver.settings.rayCount = value.at("Angles").at("NumRays").get<std::size_t>();
    input.solver.settings.minLaunchAngle = value.at("Angles").at("Start").get<double>();
    input.solver.settings.maxLaunchAngle = value.at("Angles").at("End").get<double>();
    auto& profile = input.medium.soundSpeed;
    const auto& oneDimension = sound.at("Dim1");
    const auto& twoDimensions = sound.at("Dim2");
    profile.depth = oneDimension.at("Depth").get<std::vector<double>>();
    profile.range = twoDimensions.at("Distance").get<std::vector<double>>();
    Require(profile.depth.size() >= 2 && profile.range.size() >= 2, "直接参考需要至少两层两列的完整二维声速场");
    const auto& matrix = twoDimensions.at("C2D");
    Require(matrix.size() == profile.depth.size(), "原声速矩阵深度数不一致");
    for (std::size_t row = 0; row < matrix.size(); ++row) {
        const auto values = matrix.at(row).get<std::vector<double>>();
        Require(values.size() == profile.range.size(), "原声速矩阵距离数不一致");
        Require(
            !values.empty() && oneDimension.at("C").at(row).get<double>() == values.front(),
            "原一维声速与二维首列不一致"
        );
        profile.speed.insert(profile.speed.end(), values.begin(), values.end());
    }
    RequireConstant(oneDimension.at("AlphaI"), profile.depth.size(), 0.0);
    RequireConstant(oneDimension.at("BetaR"), profile.depth.size(), 0.0);
    RequireConstant(oneDimension.at("BetaI"), profile.depth.size(), 0.0);
    RequireConstant(oneDimension.at("Density"), profile.depth.size(), 1.0);
    const auto& boundary = value.at("Boudnary");
    const auto& surface = boundary.at("Surface");
    Require(surface.at("type") == "vacuum" && surface.at("InputType") == "None", "直接参考需要原真空海面");
    Require(
        surface.at("Shape").at("Depth").empty() && surface.at("Shape").at("Distance").empty(),
        "直接参考不包含海面形状数组"
    );
    const auto& bottom = boundary.at("Bottom");
    Require(bottom.at("type") == "halfspace" && bottom.at("InputType") == "LinearLong", "直接参考需要沿程半空间底质");
    input.medium.bathymetry.range = bottom.at("Shape").at("Distance").get<std::vector<double>>();
    input.medium.bathymetry.waterDepth = bottom.at("Shape").at("Depth").get<std::vector<double>>();
    input.medium.bottomRange = input.medium.bathymetry.range;
    const auto& materials = bottom.at("Geo");
    for (std::size_t index = 0; index < input.medium.bottomRange.size(); ++index) {
        input.medium.bottomMaterials.push_back(
            {materials.at("AlphaR").at(index).get<double>(), materials.at("AlphaI").at(index).get<double>(),
             materials.at("BetaR").at(index).get<double>(), materials.at("BetaI").at(index).get<double>(),
             materials.at("Density").at(index).get<double>()}
        );
    }
    Require(!input.medium.bottomMaterials.empty(), "直接参考底质为空");
    const auto& first = input.medium.bottomMaterials.front();
    const auto& halfspace = bottom.at("halfspace");
    Require(halfspace.at("Depth").get<double>() == profile.depth.back(), "原半空间深度必须是声速末层");
    Require(
        halfspace.at("AlphaR").get<double>() == first.compressionalSpeed &&
            halfspace.at("AlphaI").get<double>() == first.compressionalAttenuation &&
            halfspace.at("BetaR").get<double>() == first.shearSpeed &&
            halfspace.at("BetaI").get<double>() == first.shearAttenuation &&
            halfspace.at("Density").get<double>() == first.density,
        "原半空间材料必须与首个沿程材料一致"
    );
    return input;
}

std::string UnitName(AttenuationUnit unit)
{
    const auto found =
        std::find_if(kUnits.begin(), kUnits.end(), [unit](const auto& entry) { return entry.second == unit; });
    Require(found != kUnits.end(), "实际衰减单位没有原字符串映射");
    return found->first;
}

/** @brief 仅从当前实际输入生成物理记录，不从原 JSON 回填数据或额外舍入。 */
Json Physical(const SectionInput& input, const SolverParameters& solver, std::size_t threads)
{
    Require(
        solver.settings.fieldMode == FieldMode::kIncoherent &&
            solver.settings.beamType == BeamType::kGaussianCartesian &&
            solver.settings.soundSpeedInterpolation == SoundSpeedInterpolation::kQuadratic &&
            solver.surfaceBoundary == SurfaceBoundary::kVacuum && solver.bottomBoundary == BottomBoundary::kHalfSpace &&
            !solver.verticalArray.enabled,
        "实际 codec 或求解参数与直接参考的固定 TL 分支不一致"
    );
    const auto& sound = input.medium.soundSpeed;
    Json firstColumn = Json::array();
    Json matrix = Json::array();
    for (std::size_t depth = 0; depth < sound.depth.size(); ++depth) {
        Json row = Json::array();
        for (std::size_t range = 0; range < sound.range.size(); ++range) {
            row.push_back(sound.speed.at(depth * sound.range.size() + range));
        }
        firstColumn.push_back(row.at(0));
        matrix.push_back(std::move(row));
    }
    const std::vector<double> zeros(sound.depth.size(), 0.0);
    const std::vector<double> densities(sound.depth.size(), 1.0);
    Json geo = {
        {"AlphaR", Json::array()},
        {"AlphaI", Json::array()},
        {"BetaR", Json::array()},
        {"BetaI", Json::array()},
        {"Density", Json::array()}
    };
    for (const auto& material : input.medium.bottomMaterials) {
        geo["AlphaR"].push_back(material.compressionalSpeed);
        geo["AlphaI"].push_back(material.compressionalAttenuation);
        geo["BetaR"].push_back(material.shearSpeed);
        geo["BetaI"].push_back(material.shearAttenuation);
        geo["Density"].push_back(material.density);
    }
    const auto& first = input.medium.bottomMaterials.front();
    Json halfspace{
        {"Depth", sound.depth.back()}, {"AlphaR", first.compressionalSpeed}, {"AlphaI", first.compressionalAttenuation},
        {"BetaR", first.shearSpeed},   {"BetaI", first.shearAttenuation},    {"Density", first.density}
    };
    return {
        {"NMedia", 1},
        {"NumThreads", threads},
        {"is_Velocity", false},
        {"freq", input.frequency},
        {"SrcDepth", {input.sourceDepth}},
        {"RecvRange", {{"Start", input.grid.startRange}, {"End", input.grid.endRange}, {"NRr", input.grid.rangeCount}}},
        {"RecvDepth", {{"Start", input.grid.startDepth}, {"End", input.grid.endDepth}, {"NRz", input.grid.depthCount}}},
        {"RunType", "Incoherent"},
        {"BeamType", "B"},
        {"deltas", solver.settings.step},
        {"Box", {{"r", solver.settings.boxRange / 1000.0}, {"z", solver.settings.boxDepth}}},
        {"Angles",
         {{"Start", solver.settings.minLaunchAngle},
          {"End", solver.settings.maxLaunchAngle},
          {"NumRays", solver.settings.rayCount}}},
        {"SSP",
         {{"Thorp", solver.absorptionModel == AbsorptionModel::kThorp},
          {"Franc_Garr", solver.absorptionModel == AbsorptionModel::kFrancoisGarrison},
          {"AttnUnit", UnitName(solver.attenuationUnit)},
          {"interpType", "Quad"},
          {"Dim1",
           {{"Depth", sound.depth},
            {"C", firstColumn},
            {"AlphaI", zeros},
            {"BetaR", zeros},
            {"BetaI", zeros},
            {"Density", densities}}},
          {"Dim2", {{"Distance", sound.range}, {"C2D", matrix}}}}},
        {"Boudnary",
         {{"Surface",
           {{"type", "vacuum"},
            {"InputType", "None"},
            {"Shape", {{"Depth", Json::array()}, {"Distance", Json::array()}}}}},
          {"Bottom",
           {{"type", "halfspace"},
            {"InputType", "LinearLong"},
            {"Shape", {{"Depth", input.medium.bathymetry.waterDepth}, {"Distance", input.medium.bathymetry.range}}},
            {"Geo", geo},
            {"halfspace", halfspace}}}}},
        {"TxVerticalArray", {{"Enable", false}}}
    };
}

SectionInput Roundtrip(const SectionInput& input)
{
    const SectionTask task{{0, 0, SourceRole::kSingle}, input, {}};
    auto encoded = SectionCodec::EncodeTask(task);
    if (const auto* failure = std::get_if<SectionCodecFailure>(&encoded)) {
        throw std::runtime_error(failure->message);
    }
    const auto& bytes = std::get<std::string>(encoded);
    DecodeOptions decodeOptions;
    decodeOptions.receivedCapacity = bytes.capacity() + 1;
    auto decoded = SectionCodec::DecodeTask(bytes, decodeOptions);
    if (const auto* failure = std::get_if<SectionCodecFailure>(&decoded)) {
        throw std::runtime_error(failure->message);
    }
    return std::get<SectionTask>(std::move(decoded)).input;
}
}  // namespace

int main(int argc, char** argv)
{
    try {
        Require(argc == 3, "用法：DirectPhysicsConsumer <原物理JSON> <结果JSON>");
        std::ifstream stream(argv[1]);
        Require(static_cast<bool>(stream), "无法读取原物理输入");
        Json original;
        stream >> original;
        const auto input = Roundtrip(ReadInput(original));
        const auto checked = InputContract::Check(input);
        if (const auto* failure = std::get_if<InputFailure>(&checked)) {
            throw std::runtime_error(failure->message);
        }
        auto effective = input.solver;
        std::get<InputContract>(checked).ApplyTo(effective);
        SolverControl control;
        control.maxThreads = original.at("NumThreads").get<std::size_t>();
        auto solved = TlSolver::Solve(input, control);
        if (const auto* failure = std::get_if<SolverFailure>(&solved)) {
            throw std::runtime_error(failure->message);
        }
        const auto& field = std::get<SectionField>(solved);
        Require(field.effectiveParameters == effective, "结果实际求解参数与同一输入归一化不一致");
        Json output{
            {"wirePhysical", Physical(input, input.solver, control.maxThreads)},
            {"effectivePhysical", Physical(input, field.effectiveParameters, control.maxThreads)},
            {"range", field.range},
            {"depth", field.depth},
            {"rangeCount", field.range.size()},
            {"depthCount", field.depth.size()},
            {"tl", field.tl},
            {"minimum", field.minTl},
            {"displayThreshold", field.displayMinTl},
            {"ignoredNonTlMetadata", {"Title", "Reverb"}}
        };
        std::ofstream result(argv[2]);
        Require(static_cast<bool>(result), "无法写入直接物理对照结果");
        result << output.dump(2) << '\n';
        Require(static_cast<bool>(result), "直接物理对照结果写入失败");
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << "直接物理对照失败：" << failure.what() << '\n';
        return 1;
    }
}

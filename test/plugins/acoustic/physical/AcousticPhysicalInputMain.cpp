#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "acoustic/Acoustic.h"
#include "acoustic_protocol/AcousticProtocol.h"
#include "application/AcousticConfiguration.h"
#include "calculation/AcousticEnvironmentPreparer.h"
#include "infra/config/YamlReader.h"
#include "request/AcousticInput.h"
namespace {
using Json = nlohmann::json;
using namespace dcp::acoustic;
using namespace dcp::acoustic_plugin;
template <class T, class E>
T Take(std::variant<T, E> result)
{
    if (const auto* error = std::get_if<E>(&result))
        throw std::runtime_error(error->message);
    return std::get<T>(std::move(result));
}
std::string Read(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        throw std::runtime_error("物理消费者输入不可读：" + path);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
Json Solver(const SolverParameters& v)
{
    Json j;
    j["fieldMode"] = static_cast<int>(v.settings.fieldMode);
    j["beamType"] = static_cast<int>(v.settings.beamType);
    j["beamWidth"] = static_cast<int>(v.settings.beamWidth);
    j["beamCurvature"] = static_cast<int>(v.settings.beamCurvature);
    j["soundSpeedInterpolation"] = static_cast<int>(v.settings.soundSpeedInterpolation);
    j["surfaceBoundary"] = static_cast<int>(v.surfaceBoundary);
    j["bottomBoundary"] = static_cast<int>(v.bottomBoundary);
    j["absorptionModel"] = static_cast<int>(v.absorptionModel);
    j["attenuationUnit"] = static_cast<int>(v.attenuationUnit);
    j["beamShift"] = v.settings.beamShift;
    j["rayCount"] = v.settings.rayCount;
    j["minLaunchAngle"] = v.settings.minLaunchAngle;
    j["maxLaunchAngle"] = v.settings.maxLaunchAngle;
    j["step"] = v.settings.step;
    j["boxRange"] = v.settings.boxRange;
    j["boxDepth"] = v.settings.boxDepth;
    const auto& a = v.verticalArray;
    // v2只传实际阵元；历史对照count由该唯一几何推导，不回写数值输入或旧metadata。
    const auto elementCount = a.actual.elementDepths.empty() ? a.elementCount : a.actual.elementDepths.size();
    j["verticalArray"] = {
        {"enabled", a.enabled},
        {"elementCount", elementCount},
        {"elementSpacing", a.elementSpacing},
        {"elementDepths", a.actual.elementDepths},
        {"steeringAngle", a.actual.steeringAngle},
        {"normalizePower", a.actual.normalizePower},
        {"phaseSign", a.actual.phaseSign}
    };
    return j;
}
Json Input(const SectionInput& v, const PreparationRecord& p)
{
    const auto& g = v.grid;
    const auto& m = v.medium;
    Json mats = Json::array(), src = Json::array();
    for (const auto& x : m.bottomMaterials)
        mats.push_back(
            {{"compressionalSpeed", x.compressionalSpeed},
             {"compressionalAttenuation", x.compressionalAttenuation},
             {"shearSpeed", x.shearSpeed},
             {"shearAttenuation", x.shearAttenuation},
             {"density", x.density}}
        );
    for (const auto& x : p.provenance)
        src.push_back(
            {{"datasetId", x.datasetId},
             {"quantity", x.quantity},
             {"fingerprint", x.fingerprint},
             {"timeIndex", x.timeIndex},
             {"observationsApplied", x.observationsApplied}}
        );
    return {
        {"frequency", v.frequency},
        {"sourceDepth", v.sourceDepth},
        {"grid",
         {{"startRange", g.startRange},
          {"endRange", g.endRange},
          {"rangeCount", g.rangeCount},
          {"startDepth", g.startDepth},
          {"endDepth", g.endDepth},
          {"depthCount", g.depthCount}}},
        {"solver", Solver(v.solver)},
        {"medium",
         {{"soundSpeed", {{"range", m.soundSpeed.range}, {"depth", m.soundSpeed.depth}, {"speed", m.soundSpeed.speed}}},
          {"bathymetry", {{"range", m.bathymetry.range}, {"waterDepth", m.bathymetry.waterDepth}}},
          {"bottomRange", m.bottomRange},
          {"bottomMaterials", std::move(mats)}}},
        {"preparation", {{"sources", std::move(src)}, {"rule", p.preparationRule}, {"warnings", p.warnings}}}
    };
}
Json Field(const SectionField& f)
{
    Json minimum = nullptr;
    if (!f.tl.empty())
        minimum = f.minTl;
    return {
        {"range", f.range},
        {"depth", f.depth},
        {"tl", f.tl},
        {"minimum", minimum},
        {"displayThreshold", f.displayMinTl},
        {"effectiveParameters", Solver(f.effectiveParameters)}
    };
}
const char* Role(SourceRole role)
{
    switch (role) {
        case SourceRole::kSingle:
            return "single";
        case SourceRole::kReceive:
            return "receive";
        case SourceRole::kTransmit:
            return "transmit";
    }
    throw std::runtime_error("物理消费者角色未知");
}
Json RunCase(
    const AcousticInput& input, const AcousticCase& item, const AcousticDataCatalog& catalog, bool solve,
    std::size_t threads
)
{
    const auto& prop = input.Propagation();
    const auto sources = item.Sources();
    Json result = {
        {"index", item.Index()},
        {"requiresCalculation", item.IsCalculated(prop.acType)},
        {"roles", Json::array()},
        {"directions", Json::array()},
        {"parameters",
         {{"longitude", item.Longitude()},
          {"latitude", item.Latitude()},
          {"frequency", item.Frequency()},
          {"sonarDepth", item.SonarDepth()},
          {"targetDepth", item.TargetDepth()},
          {"calType", item.CalType()},
          {"acType", prop.acType}}}
    };
    if (!item.IsCalculated(prop.acType)) {
        result["outcome"] = "NOT_CALCULATED";
        for (std::size_t d = 0; d < prop.directions.size(); ++d)
            result["directions"].push_back(
                {{"index", d}, {"bearing", prop.directions[d]}, {"displayThreshold", d == 0 ? 160.0 : 0.0}}
            );
        return result;
    }
    auto plan = Take(item.MakePlan(prop, input.TaskParameters()));
    auto options = Take(catalog.Resolve(input.SourceFiles()));
    options.observation = input.TaskParameters().observation;
    dcp::environment::EnvironmentReader reader;
    auto preparer = Take(AcousticEnvironmentPreparer::Create(reader, options, plan));
    const auto origin = Take(preparer.InspectOrigin());
    result["origin"] = {{"soundSpeed", origin.soundSpeed}, {"waterDepth", origin.waterDepth}};
    result["planningSize"] = preparer.PlanningSize();
    result["sources"] = Json::array();
    for (const auto& s : preparer.DataSources())
        result["sources"].push_back(
            {{"datasetId", s.datasetId},
             {"quantity", s.quantity},
             {"fingerprint", s.fingerprint},
             {"timeIndex", s.timeIndex},
             {"path", s.path}}
        );
    std::vector<double> depths;
    for (const auto& s : sources) {
        bool propagates = item.CanPropagate(s.sourceDepth, origin);
        if (propagates)
            depths.push_back(s.sourceDepth);
        result["roles"].push_back(
            {{"role", Role(s.sourceRole)},
             {"sourceDepth", s.sourceDepth},
             {"noPropagation", !propagates},
             {"directions", Json::array()}}
        );
    }
    if (!depths.empty()) {
        if (const auto failure = item.CheckPropagationMode(input.TaskParameters())) {
            throw std::runtime_error(failure->message);
        }
    }
    std::vector<std::vector<SectionField>> fields(sources.size());
    for (std::size_t d = 0; d < prop.directions.size(); ++d) {
        auto section = Take(preparer.ReadCaseSection(d));
        std::optional<PreparedSection> base;
        if (!depths.empty())
            base.emplace(Take(preparer.PrepareCaseSection(std::move(section), depths)));
        auto remaining = depths.size();
        for (std::size_t r = 0; r < sources.size(); ++r) {
            const auto& s = sources[r];
            Json actual = {{"index", d}, {"bearing", prop.directions[d]}};
            if (!item.CanPropagate(s.sourceDepth, origin)) {
                double n = std::floor(prop.calRange / prop.rangeResolution) + 1.0;
                if (!std::isfinite(n) || n < 1.0 || n > static_cast<double>(kMaxAcousticCells / 70))
                    throw std::runtime_error("无传播索引网格超出实际容量");
                auto f = Take(MakeConstantField(
                    {0.0, prop.rangeResolution * 1000.0, static_cast<std::size_t>(n), prop.depthResolution,
                     input.TaskParameters().solver}
                ));
                actual["field"] = Field(f);
                actual["field"].erase("effectiveParameters");
                fields[r].push_back(std::move(f));
            } else {
                if (!base)
                    throw std::runtime_error("传播角色没有完整准备值");
                std::optional<PreparedSection> owned;
                if (remaining == 1)
                    owned.emplace(std::move(base.value()));
                else
                    owned.emplace(base.value());
                --remaining;
                auto prepared =
                    Take(PrepareSource(std::move(owned.value()), s.sourceDepth, plan.Parameters().solver.verticalArray)
                    );
                const SectionKey key{item.Index(), d, s.sourceRole};
                auto wire =
                    Take(SectionCodec::EncodeTask({key, std::move(prepared.input), std::move(prepared.preparation)}));
                const DecodeOptions decodeOptions{0, 0, wire.capacity() + 1};
                auto decoded = Take(SectionCodec::DecodeTask(wire, decodeOptions));
                actual["wireSize"] = wire.size();
                actual["preparedWire"] = Input(decoded.input, decoded.preparation);
                auto effective = decoded.input;
                Take(InputContract::Check(effective)).ApplyTo(effective.solver);
                actual["effectiveInput"] = Input(effective, decoded.preparation);
                actual["effectiveEngine"] = Solver(effective.solver);
                if (solve) {
                    SolverControl control;
                    control.maxThreads = threads;
                    auto f = Take(TlSolver::Solve(std::move(decoded.input), control));
                    actual["effectiveEngine"] = Solver(f.effectiveParameters);
                    actual["field"] = Field(f);
                    fields[r].push_back(std::move(f));
                }
            }
            if (const auto error = preparer.VerifyData())
                throw std::runtime_error(error->message);
            result["roles"][r]["directions"].push_back(std::move(actual));
        }
    }
    result["outcome"] = "PREPARED";
    if (solve || depths.empty()) {
        result["outcome"] = "CALCULATED";
        std::vector<SectionField> combined;
        for (std::size_t d = 0; d < prop.directions.size(); ++d) {
            if (sources.size() == 1)
                combined.push_back(std::move(fields[0][d]));
            else
                combined.push_back(Take(AverageFields(std::move(fields[0][d]), std::move(fields[1][d]))));
        }
        auto prefix = combined.front().depth.size();
        for (const auto& f : combined)
            if (!f.depth.empty() && f.depth.size() <= prefix)
                prefix = f.depth.size();
        // 原get_minBZ_int首项0保持0；这里只选每工况前缀，纯裁剪在core唯一维护。
        for (std::size_t d = 0; d < combined.size(); ++d) {
            auto f = Take(CropField(std::move(combined[d]), prefix));
            auto delivered = Field(f);
            delivered.erase("effectiveParameters");
            result["directions"].push_back(
                {{"index", d}, {"bearing", prop.directions[d]}, {"field", std::move(delivered)}}
            );
        }
    }
    if (const auto error = preparer.VerifyData())
        throw std::runtime_error(error->message);
    return result;
}
}  // namespace
int main(int argc, char** argv)
{
    try {
        std::map<std::string, std::string> options;
        bool solve = false;
        for (int i = 1; i < argc; ++i) {
            std::string key = argv[i];
            if (key == "--solve")
                solve = true;
            else if (i + 1 < argc && (key == "--plan" || key == "--task" || key == "--config" || key == "--output" ||
                                      key == "--threads"))
                options.emplace(key, argv[++i]);
            else
                throw std::runtime_error("消费者参数未知或缺值：" + key);
        }
        auto input = Take(AcousticInput::Create(Read(options.at("--plan")), Read(options.at("--task"))));
        auto path = std::filesystem::path(options.at("--config"));
        auto catalog = dcp::plugin::ReadAcousticDataCatalog(dcp::YamlReader(path), path);
        std::size_t threads = 1;
        if (options.count("--threads"))
            threads = std::stoull(options.at("--threads"));
        if (threads == 0)
            throw std::runtime_error("线程数必须为正");
        Json output = {{"schema", "s7-physical-consumer/v1"}, {"threads", threads}, {"cases", Json::array()}};
        for (const auto& item : input.Cases())
            output["cases"].push_back(RunCase(input, item, catalog, solve, threads));
        std::ofstream stream(options.at("--output"));
        stream << output.dump(2) << '\n';
        // 输出真实double往返值，绝不打印六位外观来掩盖未发生的输入量化。
        if (!stream)
            throw std::runtime_error("消费者结果写入失败");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "独立物理消费者失败：" << error.what() << '\n';
        return 1;
    }
}

#include <cmath>
#include <cstddef>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <netcdf.h>
#include <nlohmann/json.hpp>

#include "environment/Environment.h"

namespace {
using Json = nlohmann::json;
using namespace dcp::environment;

void CheckNc(int code)
{
    if (code != NC_NOERR) {
        throw std::runtime_error(std::string("原值旁路读取失败：") + nc_strerror(code));
    }
}

Json Number(double value)
{
    if (std::isnan(value)) {
        return "NaN";
    }
    if (!std::isfinite(value)) {
        return value > 0 ? "Infinity" : "-Infinity";
    }
    return value;
}

template <typename TValue>
Json Numbers(const std::vector<TValue>& values)
{
    Json output = Json::array();
    for (auto value : values) {
        output.push_back(Number(static_cast<double>(value)));
    }
    return output;
}

/** 只在测试边界读取原 NC 值；不应用 CF 缩放、缺测策略或物理默认。 */
class OriginalValues final
{
public:
    explicit OriginalValues(const std::string& path) { CheckNc(nc_open(path.c_str(), NC_NOWRITE, &m_handle)); }
    ~OriginalValues() { nc_close(m_handle); }
    OriginalValues(const OriginalValues&) = delete;
    OriginalValues& operator=(const OriginalValues&) = delete;

    bool Has(const std::string& name) const
    {
        int variable = 0;
        const int code = nc_inq_varid(m_handle, name.c_str(), &variable);
        if (code == NC_ENOTVAR) {
            return false;
        }
        CheckNc(code);
        return true;
    }

    std::vector<double> Axis(const std::string& name) const
    {
        int variable = 0;
        CheckNc(nc_inq_varid(m_handle, name.c_str(), &variable));
        int rank = 0;
        CheckNc(nc_inq_varndims(m_handle, variable, &rank));
        if (rank != 1) {
            throw std::runtime_error("原坐标轴必须为一维");
        }
        int dimension = 0;
        CheckNc(nc_inq_vardimid(m_handle, variable, &dimension));
        std::size_t count = 0;
        CheckNc(nc_inq_dimlen(m_handle, dimension, &count));
        std::vector<double> result(count);
        CheckNc(nc_get_var_double(m_handle, variable, result.data()));
        return result;
    }

    Json Value(const std::string& name, const std::vector<std::size_t>& indices) const
    {
        int variable = 0;
        CheckNc(nc_inq_varid(m_handle, name.c_str(), &variable));
        int rank = 0;
        CheckNc(nc_inq_varndims(m_handle, variable, &rank));
        if (rank < 0 || static_cast<std::size_t>(rank) != indices.size()) {
            throw std::runtime_error("原矩阵维序与测试索引不符");
        }
        double value = 0.0;
        CheckNc(nc_get_var1_double(m_handle, variable, indices.data(), &value));
        return Number(value);
    }

private:
    int m_handle = -1;
};

std::string Quantity(const std::string& type)
{
    if (type == "sound") {
        return "sound_speed.m_per_s";
    }
    if (type == "bathy") {
        return "water_depth.m";
    }
    if (type == "sss") {
        return "bottom.sound_speed.m_per_s";
    }
    if (type == "alpha") {
        return "bottom.attenuation.raw";
    }
    if (type == "density") {
        return "bottom.density.g_per_cm3";
    }
    throw std::invalid_argument("未知原读取对照类型");
}

const SourceRecord& Source(const SectionEnvironmentSession& session, const std::string& quantity)
{
    const SourceRecord* selected = nullptr;
    for (const auto& source : session.Sources()) {
        if (source.quantity == quantity) {
            if (selected != nullptr) {
                throw std::runtime_error("实际来源重复");
            }
            selected = &source;
        }
    }
    if (selected == nullptr) {
        throw std::runtime_error("实际来源缺失");
    }
    return *selected;
}

const NativeSectionSampling& Sampling(const SectionEnvironmentPlan& plan, const std::string& type)
{
    if (type == "sound") {
        return plan.soundSpeed;
    }
    if (type == "bathy") {
        return plan.bathymetry;
    }
    if (type == "sss") {
        return plan.compressionalSpeed;
    }
    if (type == "alpha") {
        return plan.attenuation;
    }
    return plan.density;
}

Json SamplingValues(const NativeSectionSampling& sampling)
{
    return {
        {"labelRange", sampling.labelRange},
        {"geographicRange", sampling.geographicRange},
        {"geographicDistance", sampling.geographicDistance},
        {"longitude", sampling.longitude},
        {"latitude", sampling.latitude},
        {"longitudeIndices", sampling.longitudeIndices},
        {"latitudeIndices", sampling.latitudeIndices}
    };
}

Json Processed(const EnvironmentSection& section, const std::string& type)
{
    if (type == "sound") {
        Json output = Json::array();
        const auto count = section.soundSpeed.range.size();
        if (count == 0 || section.soundSpeed.speed.size() != count * section.soundSpeed.depth.size()) {
            throw std::runtime_error("新读取返回的声速矩阵尺寸不完整");
        }
        for (std::size_t point = 0; point < count; ++point) {
            Json column = Json::array();
            for (std::size_t depth = 0; depth < section.soundSpeed.depth.size(); ++depth) {
                column.push_back(Number(section.soundSpeed.speed[depth * count + point]));
            }
            output.push_back(std::move(column));
        }
        return output;
    }
    if (type == "bathy") {
        return Numbers(section.bathymetry.waterDepth);
    }
    if (type == "sss") {
        return Numbers(section.materials.compressionalSpeed);
    }
    if (type == "alpha") {
        return Numbers(section.materials.attenuation);
    }
    return Numbers(section.materials.density);
}

SectionEnvironmentRequest Request(const Json& input)
{
    SectionEnvironmentRequest request;
    request.soundSpeed.path = input.at("soundPath").get<std::string>();
    request.soundSpeed.datasetId = "native-test-sound";
    request.bathymetry.path = input.at("bathymetryPath").get<std::string>();
    request.bathymetry.datasetId = "native-test-bathymetry";
    if (input.at("regional").get<bool>()) {
        request.soundSpeedLayout = SoundSpeedLayout::kRegionalDepthLatLon;
    }
    request.resourceRoot = input.at("resourceRoot").get<std::string>();
    request.longitude = input.at("longitude").get<double>();
    request.latitude = input.at("latitude").get<double>();
    request.queryRange = input.at("queryRange").get<double>();           // 输入单位米。
    request.bearings = input.at("bearings").get<std::vector<double>>();  // 输入单位度。
    request.frequency = input.at("frequency").get<double>();             // 输入单位 Hz。
    request.calendarMonth = input.at("calendarMonth").get<std::size_t>();
    return request;
}

Json Read(const Json& input)
{
    // Reader 在 OpenSections 返回后销毁，以实际读取证明 Session 不借用 Reader 生命周期。
    auto opened = [&input] {
        EnvironmentReader reader;
        return reader.OpenSections(Request(input.at("request")));
    }();
    if (const auto* failure = std::get_if<EnvironmentReadFailure>(&opened)) {
        throw std::runtime_error("原生会话规划失败：" + failure->message);
    }
    auto session = std::get<SectionEnvironmentSession>(std::move(opened));
    const auto type = input.at("type").get<std::string>();
    const auto quantity = Quantity(type);
    const auto& source = Source(session, quantity);
    OriginalValues original(source.path);
    const bool sound = type == "sound";
    const bool regional = sound ? original.Has("SVEL") : type != "bathy";
    const auto latitude = original.Axis(regional ? "LAT" : "lat");
    const auto longitude = original.Axis(regional ? "LON" : "lon");
    std::vector<double> depth;
    if (sound) {
        depth = original.Axis(regional ? "DEPTH" : "depth");
    }
    std::string variable = type;
    if (sound) {
        variable = regional ? "SVEL" : "sp_array";
    } else if (type == "bathy") {
        variable = "elevation";
    } else if (type == "sss") {
        variable = "SSS";
    } else if (type == "alpha") {
        variable = "ALPHA";
    } else if (type == "density") {
        variable = "SD";
    }
    Json output{
        {"sourcePath", source.path},
        {"sourceQuantity", source.quantity},
        {"regional", regional},
        {"latitudeAxis", latitude},
        {"longitudeAxis", longitude},
        {"depth", depth},
        {"planningSize", session.PlanningSize()},
        {"sections", Json::array()},
        {"sources", Json::array()},
        {"frozenSources", Json::array()}
    };
    for (const auto& item : session.Sources()) {
        output["sources"].push_back(
            {{"path", item.path}, {"quantity", item.quantity}, {"fingerprint", item.fingerprint}}
        );
    }
    for (const auto& item : session.FrozenSources()) {
        output["frozenSources"].push_back(
            {{"path", item.path}, {"quantity", item.quantity}, {"fingerprint", item.fingerprint}}
        );
    }
    if (session.SectionCount() != input.at("request").at("bearings").size() || session.SectionCount() == 0) {
        throw std::runtime_error("原生方位选择为空或不完整");
    }
    for (std::size_t index = 0; index < session.SectionCount(); ++index) {
        const auto* plan = session.Plan(index);
        if (plan == nullptr) {
            throw std::runtime_error("有效方位没有规划值");
        }
        const auto& sampling = Sampling(*plan, type);
        Json raw = Json::array();
        for (std::size_t point = 0; point < sampling.labelRange.size(); ++point) {
            const auto latitudeIndex = sampling.latitudeIndices.at(point);
            const auto longitudeIndex = sampling.longitudeIndices.at(point);
            if (latitudeIndex < 0 || longitudeIndex < 0) {
                raw.push_back("Outside");
                continue;
            }
            const auto lat = static_cast<std::size_t>(latitudeIndex);
            const auto lon = static_cast<std::size_t>(longitudeIndex);
            if (sound) {
                Json column = Json::array();
                for (std::size_t k = 0; k < depth.size(); ++k) {
                    column.push_back(original.Value(variable, {k, lat, lon}));
                }
                raw.push_back(std::move(column));
            } else {
                raw.push_back(original.Value(variable, {lat, lon}));
            }
        }
        auto read = session.ReadSection(index);
        if (const auto* failure = std::get_if<EnvironmentReadFailure>(&read)) {
            throw std::runtime_error("原生方位读取失败：" + failure->message);
        }
        const auto& section = std::get<EnvironmentSection>(read);
        auto result = SamplingValues(sampling);
        result["raw"] = std::move(raw);
        result["processed"] = Processed(section, type);
        if (sound) {
            result["fieldRange"] = section.soundSpeed.range;
        } else if (type == "bathy") {
            result["fieldRange"] = section.bathymetry.range;
        } else {
            result["fieldRange"] = section.materials.range;
        }
        result["depth"] = section.soundSpeed.depth;
        result["validSoundDepthCounts"] = section.validSoundDepthCounts;
        output["sections"].push_back(std::move(result));
    }
    if (session.Plan(session.SectionCount()) != nullptr) {
        throw std::runtime_error("越界规划索引没有返回空借用");
    }
    auto invalid = session.ReadSection(session.SectionCount());
    if (!std::holds_alternative<EnvironmentReadFailure>(invalid)) {
        throw std::runtime_error("越界读取索引没有失败");
    }
    if (auto changed = session.VerifySources()) {
        throw std::runtime_error("无修改资源的身份复核失败：" + changed->message);
    }
    output["verifiedSources"] = true;
    return output;
}
}  // namespace

int main(int argc, char** argv)
{
    try {
        if (argc != 2) {
            throw std::invalid_argument("用法：NativeEnvironmentConsumer <请求 JSON>");
        }
        std::ifstream stream(argv[1]);
        if (!stream) {
            throw std::invalid_argument("无法读取原生环境请求 JSON");
        }
        Json input;
        stream >> input;
        std::cout << Read(input).dump(2) << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "原生环境对照失败：" << error.what() << '\n';
        return 1;
    }
}

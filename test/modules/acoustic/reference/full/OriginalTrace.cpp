#include "OriginalTrace.h"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>

#include <netcdf.h>
#include <nlohmann/json.hpp>

#include "InterFace.h"
#include "QuerySpace.h"

namespace {
std::mutex traceMutex;

std::string ReadRoot(const char* name)
{
    const char* value = std::getenv(name);
    if (!value || value[0] == '\0') {
        throw std::runtime_error(std::string("原参考缺少路径配置：") + name);
    }
    std::string root(value);
    if (root.back() != '/') {
        root.push_back('/');
    }
    return root;
}

nlohmann::json Value(double value)
{
    if (std::isnan(value)) {
        return "NaN";
    }
    if (!std::isfinite(value)) {
        return value < 0 ? "-Infinity" : "Infinity";
    }
    return value;
}

void Emit(nlohmann::json value)
{
    const char* path = std::getenv("DCP_ORIGINAL_TRACE");
    if (!path) {
        throw std::runtime_error("原参考缺少中间值记录路径");
    }
    std::lock_guard<std::mutex> lock(traceMutex);
    std::ofstream output(path, std::ios::app);
    if (!output) {
        throw std::runtime_error("原参考中间值记录无法写入");
    }
    output << value.dump() << '\n';
    if (!output) {
        throw std::runtime_error("原参考中间值记录写入失败");
    }
}

nlohmann::json QueryMetadata(const Query::AcModelQuery& query)
{
    nlohmann::json item{
        {"kind", "query"},
        {"path", query.m_NcFilePath},
        {"dataType", query.m_DataType},
        {"source", query.m_DataOriginationType},
        {"variable", query.m_varStr},
        {"changedSource", query.m_isChanged},
        {"directionCount", query.m_L_Dir},
        {"pointCount", query.m_pointsNum},
        {"queryDistanceKm", query.m_Dis},
        {"latitudeResolutionDeg", query.m_DataResolutionLat},
        {"longitudeResolutionDeg", query.m_DataResolutionLon}
    };
    auto axis = [](const double* values, int length) {
        auto result = nlohmann::json::array();
        for (int i = 0; values && i < length; ++i) {
            result.push_back(Value(values[i]));
        }
        return result;
    };
    item["latitudeAxis"] = axis(query.m_LatAll, query.m_LengthLat);
    item["longitudeAxis"] = axis(query.m_LonAll, query.m_LengthLon);
    item["depthAxisM"] = axis(query.m_DepAll, query.m_LengthDep);
    item["distanceKm"] = axis(query.m_DistVec, query.m_pointsNum);
    auto latitudeIndices = nlohmann::json::array();
    auto longitudeIndices = nlohmann::json::array();
    auto maximumDepths = nlohmann::json::array();
    for (int direction = 0; direction < query.m_L_Dir; ++direction) {
        auto latitude = nlohmann::json::array();
        auto longitude = nlohmann::json::array();
        auto maximumDepth = nlohmann::json::array();
        for (int point = 0; point < query.m_pointsNum; ++point) {
            latitude.push_back(query.m_IndWd[direction][point]);
            longitude.push_back(query.m_IndJd[direction][point]);
            if (query.m_MaxDepNum) {
                maximumDepth.push_back(query.m_MaxDepNum[direction][point]);
            }
        }
        latitudeIndices.push_back(std::move(latitude));
        longitudeIndices.push_back(std::move(longitude));
        maximumDepths.push_back(std::move(maximumDepth));
    }
    item["latitudeIndices"] = std::move(latitudeIndices);
    item["longitudeIndices"] = std::move(longitudeIndices);
    item["validDepthCounts"] = std::move(maximumDepths);
    return item;
}

// 原读取结束后只读同一 NC 的实际索引值，原 raw/processed 各自独立留证。
class RawNc
{
public:
    explicit RawNc(const Query::AcModelQuery& query)
        : m_query(query)
    {
        if (nc_open(query.m_NcFilePath.c_str(), NC_NOWRITE, &m_file) != NC_NOERR) {
            throw std::runtime_error("旁路原 NC 数据无法打开");
        }
        std::string variable = query.m_varStr;
        if (query.m_DataType == SOUND) {
            variable = query.m_DataOriginationType == OPENSOURCE ? "sp_array" : "SVEL";
        } else if (query.m_DataType == BATHYMETRY) {
            variable = "elevation";
        }
        if (nc_inq_varid(m_file, variable.c_str(), &m_variable) != NC_NOERR) {
            nc_close(m_file);
            throw std::runtime_error("旁路原 NC 变量不存在：" + variable);
        }
    }

    ~RawNc() { nc_close(m_file); }
    RawNc(const RawNc&) = delete;
    RawNc& operator=(const RawNc&) = delete;

    nlohmann::json At(int direction, int point, int depth = -1) const
    {
        const int latitude = m_query.m_IndWd[direction][point];
        const int longitude = m_query.m_IndJd[direction][point];
        if (latitude < 0 || longitude < 0) {
            return "Outside";
        }
        std::vector<std::size_t> index;
        if (depth >= 0) {
            index = {
                static_cast<std::size_t>(depth), static_cast<std::size_t>(latitude), static_cast<std::size_t>(longitude)
            };
        } else {
            index = {static_cast<std::size_t>(latitude), static_cast<std::size_t>(longitude)};
        }
        // FIO 材料带深度维时按原读取固定首层。
        int dimensions = 0;
        nc_inq_varndims(m_file, m_variable, &dimensions);
        if (depth < 0 && dimensions == 3) {
            index.insert(index.begin(), 0);
        }
        if (dimensions != static_cast<int>(index.size())) {
            throw std::runtime_error("旁路 NC 索引与实际维度不符");
        }
        double value = 0.0;
        const int result = nc_get_var1_double(m_file, m_variable, index.data(), &value);
        if (result != NC_NOERR) {
            throw std::runtime_error(std::string("旁路 NC 索引读取失败：") + nc_strerror(result));
        }
        return Value(value);
    }

private:
    const Query::AcModelQuery& m_query;
    int m_file = -1;
    int m_variable = -1;
};
}  // namespace

std::string OriginalDataRoot()
{
    return ReadRoot("DCP_ORIGINAL_DATA_ROOT");
}
std::string OriginalOutputRoot()
{
    return ReadRoot("DCP_ORIGINAL_OUTPUT_ROOT");
}
std::string OriginalConfigRoot()
{
    const auto path = ReadRoot("DCP_ORIGINAL_CONFIG_ROOT");
    std::filesystem::create_directories(path);
    return path;
}

unsigned int OriginalThreadBudget()
{
    const char* value = std::getenv("DCP_ORIGINAL_THREADS");
    if (!value) {
        throw std::runtime_error("原参考线程预算未配置");
    }
    const int count = std::stoi(value);
    if (count != 1 && count != 2 && count != 4 && count != 8) {
        throw std::invalid_argument("原参考线程预算必须为 1/2/4/8");
    }
    return static_cast<unsigned int>(count);
}

void RecordParsed(
    const AcousticModelParam& parameters, int source, int arrayMode, double arrayAngle, const ObsDataParam* observation
)
{
    const auto& p = *parameters.pAPData;
    nlohmann::json item{
        {"kind", "parsed"},
        {"modelCode", p.ModelCode},
        {"attnUnit", p.AttnUnit},
        {"attn", p.Attn},
        {"surfaceType", p.Surface_Type},
        {"bottomType", p.Bottom_Type},
        {"anglesStartDeg", p.Angles_Start},
        {"anglesEndDeg", p.Angles_End},
        {"deltas", p.Deltas},
        {"numRays", p.Angles_NumRays},
        {"runType", p.RunType},
        {"beamType", p.BeamType},
        {"source", source},
        {"arrayMode", arrayMode},
        {"arrayAngleDeg", arrayAngle}
    };
    if (observation) {
        const auto& o = *observation->pObsSound;
        auto depths = nlohmann::json::array();
        auto speeds = nlohmann::json::array();
        for (int i = 0; i < o.lengthObs; ++i) {
            depths.push_back(Value(o.zObs[i]));
            speeds.push_back(Value(o.cObs[i]));
        }
        item["observation"] = {{"lengthM", o.L}, {"beta", o.beta}, {"depthM", depths}, {"soundSpeedMps", speeds}};
    }
    Emit(std::move(item));
}

void RecordQuery(const Query::AcModelQuery& query, double*** values)
{
    auto item = QueryMetadata(query);
    auto directions = nlohmann::json::array();
    auto rawDirections = nlohmann::json::array();
    const RawNc raw(query);
    for (int direction = 0; direction < query.m_L_Dir; ++direction) {
        auto points = nlohmann::json::array();
        auto rawPoints = nlohmann::json::array();
        for (int point = 0; point < query.m_pointsNum; ++point) {
            auto depths = nlohmann::json::array();
            auto rawDepths = nlohmann::json::array();
            for (int depth = 0; depth < query.m_LengthDep; ++depth) {
                depths.push_back(Value(values[direction][point][depth]));
                rawDepths.push_back(raw.At(direction, point, depth));
            }
            points.push_back(std::move(depths));
            rawPoints.push_back(std::move(rawDepths));
        }
        directions.push_back(std::move(points));
        rawDirections.push_back(std::move(rawPoints));
    }
    item["valuesDirectionPointDepth"] = std::move(directions);
    item["rawDirectionPointDepth"] = std::move(rawDirections);
    Emit(std::move(item));
}

template <typename TValue>
void RecordSurface(const Query::AcModelQuery& query, TValue** values)
{
    auto item = QueryMetadata(query);
    auto directions = nlohmann::json::array();
    auto rawDirections = nlohmann::json::array();
    const RawNc raw(query);
    for (int direction = 0; direction < query.m_L_Dir; ++direction) {
        auto points = nlohmann::json::array();
        auto rawPoints = nlohmann::json::array();
        for (int point = 0; point < query.m_pointsNum; ++point) {
            points.push_back(Value(values[direction][point]));
            rawPoints.push_back(raw.At(direction, point));
        }
        directions.push_back(std::move(points));
        rawDirections.push_back(std::move(rawPoints));
    }
    item["valuesDirectionPoint"] = std::move(directions);
    item["rawDirectionPoint"] = std::move(rawDirections);
    Emit(std::move(item));
}

void RecordQuery(const Query::AcModelQuery& query, double** values)
{
    RecordSurface(query, values);
}
void RecordQuery(const Query::AcModelQuery& query, float** values)
{
    RecordSurface(query, values);
}

void RecordResult(
    const std::string& role, double*** values, const double* minimumValues, const double* distanceKm,
    const int* depthCounts, int directionCount, int rangeCount
)
{
    nlohmann::json item{{"kind", "roleResult"}, {"role", role}, {"rangeCount", rangeCount}};
    auto directions = nlohmann::json::array();
    for (int direction = 0; direction < directionCount; ++direction) {
        auto depths = nlohmann::json::array();
        for (int depth = 0; depth < depthCounts[direction]; ++depth) {
            auto ranges = nlohmann::json::array();
            for (int range = 0; range < rangeCount; ++range) {
                ranges.push_back(Value(values[direction][depth][range]));
            }
            depths.push_back(std::move(ranges));
        }
        directions.push_back(
            {{"depthCount", depthCounts[direction]},
             {"displayMinimumDb", Value(minimumValues[direction])},
             {"tlDbDepthRange", std::move(depths)}}
        );
    }
    item["directions"] = std::move(directions);
    auto axis = nlohmann::json::array();
    for (int range = 0; range < rangeCount; ++range) {
        axis.push_back(Value(distanceKm[range]));
    }
    item["rangeAxisKm"] = std::move(axis);
    Emit(std::move(item));
}

void RecordProgress(double progress, const std::string& message, const std::string& result)
{
    Emit({{"kind", "progress"}, {"progress", progress}, {"message", message}, {"result", result}});
}

void RecordPhysicalInput(const std::string& path)
{
    std::ifstream stream(path);
    if (!stream) {
        throw std::runtime_error("原参考物理输入无法读取");
    }
    nlohmann::json input;
    stream >> input;
    Emit({{"kind", "physicalInput"}, {"path", path}, {"input", std::move(input)}});
}

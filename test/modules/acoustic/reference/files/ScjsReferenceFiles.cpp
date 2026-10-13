#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "InterFace.h"
#include "ScjsResIO.h"

// 定义来自构建时逐字提取的原 JsonPro 函数，不使用新解析器解释原任务。
// 外部原符号必须保留拼写，不能为命名检查改变原解析器调用。
// NOLINTBEGIN(readability-identifier-naming)
size_t json2input_pAPData(AcousticModelParam* parameters, std::string& text);
size_t json2input_acoustics_scjsexe(int& origin, int& arrayMode, double& angle, std::string& text);
size_t json2input_obsSound(ObsDataParam* observations, std::string& text);
// NOLINTEND(readability-identifier-naming)

namespace {
using Json = nlohmann::json;

Json LoadJson(const std::filesystem::path& path)
{
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("无法读取参考清单：" + path.string());
    }
    Json value;
    input >> value;
    return value;
}

Json ReadCase(const Json& files)
{
    const int directionCount = files.at("directionCount");
    const int rangeCount = files.at("rangeCount");
    if (directionCount <= 0 || rangeCount <= 0 || static_cast<uint64_t>(directionCount) * rangeCount > 10000000) {
        throw std::runtime_error("参考消费者网格额度无效");
    }
    int depthCount = -1;
    std::vector<double> thresholds;
    const bool depthRead = readResAllDepth(files.at("allDepthBase"), depthCount);
    const bool thresholdsRead = readResTLMinVal(files.at("minValBase"), thresholds);
    std::vector<double> boundedThresholds(
        static_cast<size_t>(directionCount), std::numeric_limits<double>::quiet_NaN()
    );
    int readCount = 0;
    const bool boundedRead =
        readResTLMinVal(files.at("minValBase"), boundedThresholds.data(), directionCount, readCount);
    bool complete = depthRead && thresholdsRead && boundedRead && depthCount >= 0 &&
                    thresholds.size() == static_cast<size_t>(directionCount) && readCount == directionCount &&
                    boundedThresholds == thresholds && files.at("layers").size() == static_cast<size_t>(depthCount);
    Json layers = Json::array();
    for (const auto& file : files.at("layers")) {
        std::vector<double> values(
            static_cast<size_t>(directionCount) * rangeCount, std::numeric_limits<double>::quiet_NaN()
        );
        const std::string base = file.at("basePath");
        const bool layerRead = readResTLAllDepLayer(base, values.data(), directionCount, rangeCount, true);
        bool cellsRead = true;
        Json cells = Json::array();
        for (int direction = 0; direction < directionCount; ++direction) {
            for (int range = 0; range < rangeCount; ++range) {
                double value = std::numeric_limits<double>::quiet_NaN();
                const bool read = readResTLAllDepOneValue(base, directionCount, rangeCount, direction, range, value);
                cells.push_back({{"read", read}, {"value", value}});
                cellsRead = cellsRead && read && std::isfinite(value) &&
                            value == values[static_cast<size_t>(direction) * rangeCount + range];
            }
        }
        const bool finite =
            std::all_of(values.begin(), values.end(), [](double value) { return std::isfinite(value); });
        complete = complete && layerRead && cellsRead && finite && file.at("depthIndex").get<size_t>() == layers.size();
        layers.push_back(
            {{"depthIndex", file.at("depthIndex")},
             {"depthM", file.at("depthM")},
             {"basePath", base},
             {"resolvedPath", resolveScjsResPath(base)},
             {"layerRead", layerRead},
             {"values", values},
             {"singleCells", cells},
             {"complete", layerRead && cellsRead && finite}}
        );
    }
    return {
        {"caseIndex", files.at("caseIndex")},
        {"resultPrefix", files.value("resultPrefix", "")},
        {"depthRead", depthRead},
        {"depthCount", depthCount},
        {"thresholdsRead", thresholdsRead},
        {"boundedThresholdsRead", boundedRead},
        {"thresholds", thresholds},
        {"layers", layers},
        {"complete", complete}
    };
}

Json ReadManifest(const Json& manifest)
{
    Json cases = Json::array();
    bool complete = !manifest.at("cases").empty();
    for (const auto& files : manifest.at("cases")) {
        Json result = ReadCase(files);
        complete = complete && result.at("complete").get<bool>();
        cases.push_back(std::move(result));
    }
    return {{"schema", "scjs-files/v1"}, {"complete", complete}, {"cases", cases}};
}

Json WriteFixture(const std::filesystem::path& root)
{
    // 两个工况有相同旧主干，按统一计划的 cases/<index>/<原前缀> 映射隔离。
    Json cases = Json::array();
    for (int index = 0; index < 5; ++index) {
        const ScjsResFormat format = index < 2 ? SCJS_RES_FORMAT_BIN : SCJS_FORMAT_TXT;
        std::filesystem::path directory = root / "cases" / std::to_string(index);
        std::filesystem::create_directories(directory);
        const std::string prefix = (directory / "fixture_").string();
        const std::string suffix = "120.500000_20.250000_150.000000_1000.000000";
        const int depthCount = index == 4 ? 0 : 2;
        const int directions = 2;
        const int ranges = 3;
        const std::vector<double> thresholds =
            index == 4 ? std::vector<double>{160.0, 0.0} : std::vector<double>{60.25 + index, 70.5 + index};
        Json files = {
            {"caseIndex", index},
            {"resultPrefix", prefix},
            {"format", format == SCJS_RES_FORMAT_BIN ? "BIN" : "TXT"},
            {"allDepthBase", prefix + "ResAllDepth_" + suffix},
            {"minValBase", prefix + "ResTLMinVal_" + suffix},
            {"directionCount", directions},
            {"rangeCount", ranges},
            {"layers", Json::array()}
        };
        if (!writeResAllDepth(files.at("allDepthBase"), depthCount, format) ||
            !writeResTLMinVal(files.at("minValBase"), thresholds.data(), directions, format)) {
            throw std::runtime_error("原参考摘要写入失败");
        }
        for (int depth = 0; depth < depthCount; ++depth) {
            std::vector<double> values{0.0, 160.0, 1.23456789 + index + depth, 140.0, 72.125, 88.5};
            std::vector<double*> rows{values.data(), values.data() + ranges};
            const std::string base = prefix + "ResTLAllDep_" + suffix + "_" + std::to_string(depth * 10);
            if (!writeResTLAllDepLayer(base, rows.data(), directions, ranges, format)) {
                throw std::runtime_error("原参考矩阵写入失败");
            }
            files["layers"].push_back({{"depthIndex", depth}, {"depthM", depth * 10}, {"basePath", base}});
        }
        cases.push_back(std::move(files));
    }
    Json manifest = {{"schema", "scjs-files-manifest/v1"}, {"cases", cases}};
    std::ofstream output(root / "manifest.json");
    output << manifest.dump(2) << '\n';
    if (!output) {
        throw std::runtime_error("参考清单写入失败");
    }
    return ReadManifest(manifest);
}

Json ParseTask(const std::filesystem::path& path)
{
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("无法读取原任务参数");
    }
    std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    AcousticModelParam parameters;
    ObsDataParam observations;
    int origin = 0;
    int arrayMode = 0;
    double arrayAngle = 0.0;
    Json result;
    try {
        result["parametersReturn"] = json2input_pAPData(&parameters, text);
        result["acousticsReturn"] = json2input_acoustics_scjsexe(origin, arrayMode, arrayAngle, text);
        if (origin == 7) {
            result["observationsReturn"] = json2input_obsSound(&observations, text);
        }
        result["exception"] = nullptr;
    } catch (const std::exception& error) {
        result["exception"] = error.what();
    }
    const auto& acoustic = *parameters.pAPData;
    result["parameters"] = {
        {"modelCode", acoustic.ModelCode},
        {"attnUnit", acoustic.AttnUnit},
        {"attn", acoustic.Attn},
        {"surfaceType", acoustic.Surface_Type},
        {"bottomType", acoustic.Bottom_Type},
        {"anglesStart", acoustic.Angles_Start},
        {"anglesEnd", acoustic.Angles_End},
        {"deltas", acoustic.Deltas},
        {"anglesNumRays", acoustic.Angles_NumRays},
        {"runType", acoustic.RunType},
        {"beamType", acoustic.BeamType}
    };
    result["acoustics"] = {{"dataOrigionType", origin}, {"arraymode", arrayMode}, {"arrayangle", arrayAngle}};
    const auto& observation = *observations.pObsSound;
    if (observation.lengthObs >= 0 && observation.lengthObs <= 10000) {
        const std::vector<double> sound(observation.cObs, observation.cObs + observation.lengthObs);
        const std::vector<double> depth(observation.zObs, observation.zObs + observation.lengthObs);
        result["observations"] = {{"l", observation.L},
                                  {"beta", observation.beta},
                                  {"lengthObs", observation.lengthObs},
                                  {"cObs", sound},
                                  {"zObs", depth},
                                  {"errorInfo", observations.errorInfo}};
    }
    return result;
}
}  // namespace

int main(int argc, char** argv)
{
    try {
        if (argc != 3) {
            throw std::runtime_error("用法：scjs_reference_files --write-fixture|--read|--parse <路径>");
        }
        Json result;
        const std::string action = argv[1];
        if (action == "--write-fixture") {
            result = WriteFixture(argv[2]);
        } else if (action == "--read") {
            result = ReadManifest(LoadJson(argv[2]));
        } else if (action == "--parse") {
            result = ParseTask(argv[2]);
        } else {
            throw std::runtime_error("未知参考动作");
        }
        std::cout << result.dump(2) << '\n';
        return result.contains("complete") && !result.at("complete").get<bool>() ? 2 : 0;
    } catch (const std::exception& error) {
        std::cerr << "原文件参考消费者失败：" << error.what() << '\n';
        return 1;
    }
}

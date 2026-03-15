/**
 * @file BellhopPlugin.cpp
 * @brief Bellhop 算法 DCP 插件实现
 *
 * 封装原 BellhopAdapter 的 Execute 逻辑为 C ABI 插件接口，
 * 同时实现 merge 函数用于合并多分片的 TL 结果。
 */

#include "plugin/DcpPluginApi.h"

#include <cstdlib>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "bhc_interface.h"

namespace {

struct TlGrid {
    std::vector<double> sz;
    std::vector<double> rz;
    std::vector<double> rr;
    std::vector<double> values;
    int ns = 0;
    int nz = 0;
    int nr = 0;
    double freq = 0.0;
};

bool ParseTlGridFromFile(const std::filesystem::path& tlPath, TlGrid& grid,
                         int ns, int nz, int nr, std::string& errorDetail) {
    std::ifstream tlFile(tlPath);
    if (!tlFile.is_open()) {
        errorDetail = "failed to open bellhop tl file: " + tlPath.string();
        return false;
    }

    grid.values.clear();
    grid.values.reserve(static_cast<size_t>(ns) * nz * nr);

    std::string line;
    for (int isz = 0; isz < ns; ++isz) {
        for (int irz = 0; irz < nz; ++irz) {
            if (!std::getline(tlFile, line)) {
                errorDetail = "unexpected end of tl file";
                return false;
            }
            std::stringstream ss(line);
            std::string token;
            int ir = 0;
            while (std::getline(ss, token, ',')) {
                if (token.empty()) continue;
                try {
                    grid.values.push_back(std::stod(token));
                } catch (...) {
                    errorDetail = "invalid tl value";
                    return false;
                }
                ++ir;
            }
            if (ir != nr) {
                errorDetail = "tl file column count mismatch";
                return false;
            }
        }
    }
    return true;
}

nlohmann::json ExportTlGridToJson(const TlGrid& grid) {
    nlohmann::json tl;
    tl["sz"] = grid.sz;
    tl["rz"] = grid.rz;
    tl["rr"] = grid.rr;

    nlohmann::json values = nlohmann::json::array();
    if (grid.ns > 0 && grid.nz > 0 && grid.nr > 0 &&
        grid.values.size() == static_cast<size_t>(grid.ns) * grid.nz * grid.nr) {
        for (int isz = 0; isz < grid.ns; ++isz) {
            nlohmann::json plane = nlohmann::json::array();
            for (int irz = 0; irz < grid.nz; ++irz) {
                nlohmann::json row = nlohmann::json::array();
                for (int ir = 0; ir < grid.nr; ++ir) {
                    size_t idx = static_cast<size_t>(isz) * grid.nz * grid.nr +
                                 static_cast<size_t>(irz) * grid.nr +
                                 static_cast<size_t>(ir);
                    row.push_back(grid.values[idx]);
                }
                plane.push_back(row);
            }
            values.push_back(plane);
        }
    }
    tl["values"] = values;
    return tl;
}

char* AllocResult(const std::string& s, int* outLen) {
    char* buf = static_cast<char*>(malloc(s.size() + 1));
    if (buf) {
        memcpy(buf, s.c_str(), s.size() + 1);
        *outLen = static_cast<int>(s.size());
    }
    return buf;
}

int DoCompute(const std::string& inputJson, std::string& outputJson) {
    auto root = nlohmann::json::parse(inputJson);

    std::string taskId = root.value("taskId", "bellhop-task");
    std::string outputDir = root.value("outputDir", "/tmp/bellhop_output");

    std::error_code ec;
    std::filesystem::create_directories(outputDir, ec);

    // Extract bellhop config
    std::vector<std::string> bellhopConfigs;
    std::vector<double> bellhopFreqs;
    bool multiCase = false;

    if (root.contains("bellhopCases") && root["bellhopCases"].is_array() &&
        !root["bellhopCases"].empty()) {
        for (const auto& c : root["bellhopCases"]) {
            bellhopConfigs.push_back(c.dump());
            bellhopFreqs.push_back(c.value("freq", 0.0));
        }
        multiCase = true;
    } else if (root.contains("bellhop") && root["bellhop"].is_object()) {
        bellhopConfigs.push_back(root["bellhop"].dump());
        bellhopFreqs.push_back(root["bellhop"].value("freq", 0.0));
    } else {
        return -1;
    }

    std::vector<TlGrid> tlList;
    std::string caseName = root.value("jobName", "default-case");

    for (size_t ci = 0; ci < bellhopConfigs.size(); ++ci) {
        std::string caseSuffix;
        if (bellhopConfigs.size() > 1) {
            caseSuffix = "_c" + std::to_string(ci);
        }

        std::filesystem::path configPath =
            std::filesystem::path(outputDir) / (taskId + caseSuffix + "_bellhop.json");
        {
            std::ofstream f(configPath);
            if (!f.is_open()) return -2;
            f << bellhopConfigs[ci];
        }

        bhc_interface iface;
        try {
            iface.from_json(configPath.string());
        } catch (...) {
            return -3;
        }

        int numThreads = iface.getNumThreads();
        if (numThreads <= 0) numThreads = 1;

        std::unique_ptr<ThreadPool> pool;
        try {
            pool = std::make_unique<ThreadPool>(static_cast<size_t>(numThreads));
            iface.setThreadPool(*pool);
        } catch (...) {
            return -4;
        }

        bool runOk = false;
        try {
            iface.run();
            runOk = true;
        } catch (...) {}

        pool.reset();
        if (!runOk) return -5;

        std::filesystem::path basePath =
            std::filesystem::path(outputDir) / (taskId + caseSuffix);
        try {
            iface.export_result(basePath.string());
        } catch (...) {
            return -6;
        }

        const auto& params = iface.getParams_const();
        const auto* pos = params.Pos;
        if (!pos) return -7;

        TlGrid grid;
        grid.ns = pos->NSz;
        grid.nz = pos->NRz_per_range;
        grid.nr = pos->NRr;
        if (grid.ns <= 0 || grid.nz <= 0 || grid.nr <= 0) return -8;

        grid.sz.reserve(grid.ns);
        for (int i = 0; i < grid.ns; ++i) grid.sz.push_back(pos->Sz[i]);
        grid.rz.reserve(grid.nz);
        for (int i = 0; i < grid.nz; ++i) grid.rz.push_back(pos->Rz[i]);
        grid.rr.reserve(grid.nr);
        for (int i = 0; i < grid.nr; ++i) grid.rr.push_back(pos->Rr[i]);

        std::filesystem::path tlPath(basePath.string() + "_tlt.txt");
        std::string errDetail;
        if (!ParseTlGridFromFile(tlPath, grid, grid.ns, grid.nz, grid.nr, errDetail)) {
            return -9;
        }

        if (ci < bellhopFreqs.size()) grid.freq = bellhopFreqs[ci];
        tlList.push_back(std::move(grid));
    }

    // Build result JSON
    nlohmann::json result;
    result["taskId"] = taskId;
    result["caseName"] = caseName;
    result["status"] = "SUCCESS";

    nlohmann::json tlArr = nlohmann::json::array();
    for (const auto& grid : tlList) {
        nlohmann::json entry;
        if (grid.freq != 0.0) entry["freq"] = grid.freq;
        entry["tl"] = ExportTlGridToJson(grid);
        tlArr.push_back(entry);
    }
    result["tlList"] = tlArr;

    outputJson = result.dump(2);
    return 0;
}

}  // namespace

// ===== DCP Plugin C ABI =====

DCP_PLUGIN_EXPORT int dcp_plugin_api_version() {
    return DCP_PLUGIN_API_VERSION;
}

DCP_PLUGIN_EXPORT const char* dcp_plugin_name() {
    return "bellhop-tl";
}

DCP_PLUGIN_EXPORT const char* dcp_plugin_description() {
    return "Bellhop Gaussian beam TL (Transmission Loss) calculator";
}

DCP_PLUGIN_EXPORT int dcp_plugin_compute(
    const char* inputJson, int inputJsonLen,
    char** outputJson, int* outputJsonLen) {

    if (!inputJson || inputJsonLen <= 0 || !outputJson || !outputJsonLen) return -1;

    try {
        std::string input(inputJson, static_cast<size_t>(inputJsonLen));
        std::string output;
        int rc = DoCompute(input, output);
        if (rc != 0) return rc;

        *outputJson = AllocResult(output, outputJsonLen);
        return *outputJson ? 0 : -100;
    } catch (const std::exception&) {
        return -99;
    }
}

DCP_PLUGIN_EXPORT void dcp_plugin_free(char* ptr) {
    free(ptr);
}

DCP_PLUGIN_EXPORT int dcp_plugin_merge(
    const char** shardResults, int shardCount,
    char** mergedJson, int* mergedJsonLen) {

    if (!shardResults || shardCount <= 0 || !mergedJson || !mergedJsonLen) return -1;

    try {
        nlohmann::json merged;
        merged["status"] = "SUCCESS";
        merged["tlList"] = nlohmann::json::array();

        for (int i = 0; i < shardCount; ++i) {
            if (!shardResults[i]) continue;
            auto shard = nlohmann::json::parse(shardResults[i], nullptr, false);
            if (shard.is_discarded()) continue;
            if (shard.contains("tlList") && shard["tlList"].is_array()) {
                for (auto& entry : shard["tlList"]) {
                    merged["tlList"].push_back(std::move(entry));
                }
            }
        }

        std::string result = merged.dump(2);
        *mergedJson = AllocResult(result, mergedJsonLen);
        return *mergedJson ? 0 : -100;
    } catch (const std::exception&) {
        return -99;
    }
}

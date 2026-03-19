/**
 * @file BellhopPlugin.cpp
 * @brief Bellhop 算法 DCP 插件实现
 *
 * 封装原 BellhopAdapter 的 Execute 逻辑为 C ABI 插件接口，
 * 同时实现 merge 函数用于合并多分片的 TL 结果。
 */

#include "plugin/DcpPluginApi.h"

#include <chrono>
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

std::string ReadFileContent(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) return {};
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

char* AllocResult(const std::string& s, int* outLen) {
    char* buf = static_cast<char*>(malloc(s.size() + 1));
    if (buf) {
        memcpy(buf, s.c_str(), s.size() + 1);
        *outLen = static_cast<int>(s.size());
    }
    return buf;
}

std::string GenerateTaskId() {
    auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
    std::ostringstream oss;
    oss << "bellhop-" << ns;
    return oss.str();
}

int DoCompute(const std::string& inputJson, std::string& outputJson) {
    std::string taskId = GenerateTaskId();
    std::string outputDir = "/tmp/bellhop_output";

    std::error_code ec;
    std::filesystem::create_directories(outputDir, ec);

    bhc_interface iface;
    try {
        iface.from_json_string(inputJson);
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

    std::filesystem::path basePath = std::filesystem::path(outputDir) / taskId;
    try {
        iface.export_result(basePath.string());
    } catch (...) {
        return -6;
    }

    std::filesystem::path tlPath(basePath.string() + "_tlt.txt");
    std::string content = ReadFileContent(tlPath);
    if (content.empty()) return -9;

    outputJson = std::move(content);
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

DCP_PLUGIN_EXPORT const char* dcp_plugin_merge_policy() {
    return "CONCAT";
}

DCP_PLUGIN_EXPORT const char* dcp_plugin_result_extension() {
    return "_tlt.txt";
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
        std::string merged;
        for (int i = 0; i < shardCount; ++i) {
            if (shardResults[i]) {
                merged += shardResults[i];
            }
        }
        *mergedJson = AllocResult(merged, mergedJsonLen);
        return *mergedJson ? 0 : -100;
    } catch (const std::exception&) {
        return -99;
    }
}

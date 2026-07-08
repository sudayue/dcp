/**
 * @file BellhopPlugin.cpp
 * @brief Bellhop 插件 IPlugin 实现
 *
 * 包含 RunBellhopCompute 算法内核和 IPlugin 接口实现。
 * 统一封装 bhc_interface 完整调用链：JSON 解析 → 线程池配置 → run() → export_result → 读取结果。
 * 序列化逻辑由 bellhop_core 的 export_result 负责，插件仅调用并读取结果文件。
 *
 * 注意：export_result 不返回文件路径，插件需根据 RunType 推断主结果文件名。
 * 这是 export_result 接口的约束，不是插件的业务逻辑。
 */

#include "BellhopPlugin.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>

#include "bhc_interface.h"
#include "ThreadPool.h"
#include "plugins/PluginConstants.h"

namespace dcp {

// ===== 辅助函数 =====

// 执行操作并捕获异常，打印错误日志后返回错误码。
template <typename F>
static int TryCall(const char* tag, int errCode, F&& fn) {
    try {
        fn();
        return kPluginErrorOk;
    } catch (const std::exception& e) {
        std::cerr << "[BellhopPlugin] " << tag << " failed: " << e.what() << std::endl;
    } catch (...) {
        std::cerr << "[BellhopPlugin] " << tag << " failed: unknown exception" << std::endl;
    }
    return errCode;
}

// 读取文件内容，限制大小防止 OOM
static int ReadFileContent(const std::string& path, size_t maxSize, std::string* out) {
    std::error_code ec;
    const auto fileSize = std::filesystem::file_size(path, ec);
    if (ec || fileSize > maxSize) {
        std::cerr << "[BellhopPlugin] file too large or unreadable: " << path << std::endl;
        return kPluginErrorAlgorithmOutput;
    }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        std::cerr << "[BellhopPlugin] failed to open file: " << path << std::endl;
        return kPluginErrorAlgorithmOutput;
    }
    out->resize(static_cast<size_t>(fileSize));
    ifs.read(out->data(), static_cast<std::streamsize>(fileSize));
    ifs.close();
    return kPluginErrorOk;
}

// ===== 算法内核 =====

int BellhopPlugin::RunBellhopCompute(const std::string& payloadJson,
                                     const std::string& outputDir,
                                     std::string& resultContent,
                                     std::string* errorMessage) {
    bhc_interface iface;

    if (int rc = TryCall("JSON parse", kPluginErrorAlgorithmInput, [&] { iface.from_json_string(payloadJson); })) {
        if (errorMessage) *errorMessage = "JSON parse failed";
        return rc;
    }

    // 每次计算创建独立线程池，避免 wait_completion() 跨请求互相等待
    const size_t poolSize = static_cast<size_t>(m_manifest.numThreads > 0 ? m_manifest.numThreads : 1);
    ThreadPool threadPool(poolSize);
    iface.setThreadPool(threadPool);

    if (int rc = TryCall("run", kPluginErrorAlgorithmRuntime, [&] { iface.run(); })) {
        if (errorMessage) *errorMessage = "bellhop run() failed";
        return rc;
    }

    // export_result 写文件到输出目录（序列化逻辑由 bellhop_core 负责）
    const std::filesystem::path prefix = std::filesystem::path(outputDir) / "result";
    if (int rc = TryCall("export result", kPluginErrorAlgorithmOutput,
                         [&] { iface.export_result(prefix.string()); })) {
        if (errorMessage) *errorMessage = "export_result failed";
        return rc;
    }

    // 确定主结果文件路径
    // export_result 不返回路径，需根据 RunType 推断——这是接口约束，不是业务逻辑
    std::string resultPath;
    std::string runType;
    try {
        auto j = bhc_json::parse(payloadJson);
        runType = j.value("RunType", "Coherent");
        if (runType == "Ray") {
            resultPath = prefix.string() + "_ray.txt";
        } else if (runType == "EigenRay") {
            resultPath = prefix.string() + "_eigenray.txt";
        } else if (runType == "Arrivals") {
            resultPath = prefix.string() + ".arr";
        } else if (runType == "Coherent" || runType == "Incoherent" || runType == "SemiCoherent") {
            bool outpres = j.value("is_outpres", false);
            resultPath = outpres ? prefix.string() + "_PRe.txt" : prefix.string() + "_tlt.txt";
        } else {
            if (errorMessage) *errorMessage = "unknown RunType: " + runType;
            return kPluginErrorAlgorithmInput;
        }
    } catch (...) {
        if (errorMessage) *errorMessage = "failed to parse RunType from payload";
        return kPluginErrorAlgorithmInput;
    }

    if (!std::filesystem::is_regular_file(resultPath)) {
        if (errorMessage) *errorMessage = "result file not found: " + resultPath;
        return kPluginErrorAlgorithmOutput;
    }

    // 读取主结果文件
    const size_t maxResultSize = static_cast<size_t>(m_manifest.maxResultSizeMb) * 1024 * 1024;
    if (int rc = ReadFileContent(resultPath, maxResultSize, &resultContent)) {
        if (errorMessage) *errorMessage = "failed to read result file: " + resultPath;
        return rc;
    }

    // 清理 export_result 生成的所有文件
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(outputDir, ec)) {
        if (entry.is_regular_file(ec) && !ec) {
            std::filesystem::remove(entry.path(), ec);
        }
    }

    return kPluginErrorOk;
}

// ===== IPlugin 实现 =====

BellhopPlugin::BellhopPlugin(const PluginManifest& manifest)
    : m_manifest(manifest) {}

BellhopPlugin::~BellhopPlugin() = default;

const PluginManifest& BellhopPlugin::GetManifest() const {
    return m_manifest;
}

int BellhopPlugin::Initialize() {
    // 预创建 result 基目录，Execute 中只需创建 requestId 子目录
    const auto resultBase = std::filesystem::path(m_manifest.pluginBaseDir) / "result";
    std::error_code ec;
    std::filesystem::create_directories(resultBase, ec);
    return ec ? kPluginErrorAlgorithmRuntime : kPluginErrorOk;
}

int BellhopPlugin::Execute(const ExecutionContext& ctx, ExecutionResult* result) {
    if (!result) {
        return kPluginErrorBusinessError;
    }

    bool algoValid = false;
    for (const auto& algo : m_manifest.algorithms) {
        if (algo == ctx.algorithm) {
            algoValid = true;
            break;
        }
    }
    if (!algoValid) {
        result->code = kPluginErrorUnknownAlgorithm;
        result->message = "unknown algorithm: " + ctx.algorithm;
        return kPluginErrorUnknownAlgorithm;
    }

    if (ctx.payloadJson.empty()) {
        result->code = kPluginErrorMissingParam;
        result->message = "payload_json is required";
        return kPluginErrorMissingParam;
    }

    // 校验 requestId 合法性，防止路径穿越
    if (ctx.requestId.empty() ||
        ctx.requestId.find("..") != std::string::npos ||
        !std::all_of(ctx.requestId.begin(), ctx.requestId.end(),
                     [](char c) { return std::isalnum(c) || c == '-' || c == '_'; })) {
        result->code = kPluginErrorMissingParam;
        result->message = "invalid request_id: must be alphanumeric with - or _";
        return kPluginErrorMissingParam;
    }

    // 基于插件根目录确定输出目录：<pluginBaseDir>/result/<requestId>/
    const std::string outputDir = (std::filesystem::path(m_manifest.pluginBaseDir) / "result" / ctx.requestId).string();
    std::error_code mkdirEc;
    std::filesystem::create_directories(outputDir, mkdirEc);
    if (mkdirEc) {
        result->code = kPluginErrorAlgorithmRuntime;
        result->message = "failed to create output dir: " + outputDir + " (" + mkdirEc.message() + ")";
        return kPluginErrorAlgorithmRuntime;
    }

    std::string resultContent;
    std::string computeError;
    const int rc = RunBellhopCompute(ctx.payloadJson, outputDir, resultContent, &computeError);
    if (rc != kPluginErrorOk) {
        result->code = rc;
        result->message = computeError.empty()
            ? "bellhop compute failed with code " + std::to_string(rc)
            : computeError;
        return rc;
    }

    result->code = kPluginErrorOk;
    result->message = "ok";
    result->result = std::move(resultContent);
    return kPluginErrorOk;
}

bool BellhopPlugin::IsHealthy() const {
    return true;
}

}  // namespace dcp

DCP_EXPORT_PLUGIN(BellhopPlugin)

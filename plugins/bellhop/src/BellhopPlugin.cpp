/**
 * @file BellhopPlugin.cpp
 * @brief Bellhop 插件 IPlugin 实现
 *
 * 包含 RunBellhopCompute 算法内核和 IPlugin 接口实现。
 * 统一封装 bhc_interface 完整调用链：JSON 解析 → 线程池配置 → run() → export_result → 验证输出。
 */

#include "BellhopPlugin.h"

#include <filesystem>
#include <memory>

#include "bhc_interface.h"
#include "ThreadPool.h"
#include "plugin/PluginConstants.h"
#include "utils/uuid.h"

namespace dcp {

// ===== 算法内核 =====

int RunBellhopCompute(const std::string& payloadJson,
                      const std::string& outputDir,
                      std::string* outputPath,
                      std::string* outputFilename) {
    const std::string runId = generate_uuid_v4();

    std::error_code ec;
    std::filesystem::create_directories(outputDir, ec);
    if (ec) {
        return -2;
    }

    bhc_interface iface;
    try {
        iface.from_json_string(payloadJson);
    } catch (...) {
        return -3;
    }

    int numThreads = iface.getNumThreads();
    if (numThreads <= 0) {
        numThreads = 1;
    }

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
    } catch (...) {
    }

    pool.reset();
    if (!runOk) {
        return -5;
    }

    const std::filesystem::path basePath =
        std::filesystem::path(outputDir) / runId;
    try {
        iface.export_result(basePath.string());
    } catch (...) {
        return -6;
    }

    const std::filesystem::path tlPath(basePath.string() + "_tlt.txt");
    if (!std::filesystem::is_regular_file(tlPath)) {
        return -9;
    }

    *outputPath = tlPath.string();
    *outputFilename = tlPath.filename().string();
    return 0;
}

// ===== IPlugin 实现 =====

BellhopPlugin::BellhopPlugin(const PluginManifest& manifest)
    : m_manifest(manifest) {}

const PluginManifest& BellhopPlugin::GetManifest() const {
    return m_manifest;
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

    if (ctx.outputDir.empty()) {
        result->code = kPluginErrorMissingParam;
        result->message = "output_dir is required";
        return kPluginErrorMissingParam;
    }
    if (ctx.payloadJson.empty()) {
        result->code = kPluginErrorMissingParam;
        result->message = "payload_json is required";
        return kPluginErrorMissingParam;
    }

    std::string outputPath;
    std::string outputFilename;
    const int rc = RunBellhopCompute(ctx.payloadJson, ctx.outputDir,
                                     &outputPath, &outputFilename);
    if (rc != 0) {
        result->code = kPluginErrorBusinessError;
        result->message = "bellhop compute failed with code " + std::to_string(rc);
        return kPluginErrorBusinessError;
    }

    result->code = kPluginErrorOk;
    result->message = "ok";
    result->resultType = "file_ref";
    result->resultPath = outputPath;
    result->resultFilename = outputFilename;
    return kPluginErrorOk;
}

bool BellhopPlugin::IsHealthy() const {
    return true;
}

}  // namespace dcp

// ===================================================================
//  C ABI 工厂导出
// ===================================================================
//
// DCP_EXPORT_PLUGIN 在 IPlugin.h 中定义，展开为：
//
//   extern "C" {
//     IPlugin* DCPCreatePlugin(const PluginManifest* m) { return new BellhopPlugin(*m); }
//     void    DCPDestroyPlugin(IPlugin* p)              { delete p; }
//   }
//
// 框架加载流程：
//   1. Worker/Standalone 从 plugin.yaml 解析 PluginManifest
//   2. dlopen("libbellhop_plugin.so") → dlsym("DCPCreatePlugin")
//   3. 调用 DCPCreatePlugin(&manifest) 创建实例，manifest 即 yaml 中声明的元信息
//   4. 框架通过 IPlugin::GetManifest() 校验运行时与声明一致
//   5. Execute() 执行算法 → 析构时调用 DCPDestroyPlugin
//
// 新增插件时只需将类名替换为新的 IPlugin 实现类即可。

DCP_EXPORT_PLUGIN(BellhopPlugin)

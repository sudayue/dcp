/**
 * @file BellhopPlugin.cpp
 * @brief Bellhop 插件 IPlugin 实现
 *
 * Execute 内部复用 RunBellhopCompute 算法内核，与原有 BellhopPluginService 逻辑一致。
 */

#include "BellhopPlugin.h"
#include "BellhopCompute.h"

#include "plugin/PluginConstants.h"

namespace dcp {

BellhopPlugin::BellhopPlugin(const PluginManifest& manifest)
    : m_manifest(manifest) {}

const PluginManifest& BellhopPlugin::GetManifest() const {
    return m_manifest;
}

int BellhopPlugin::Execute(const ExecutionContext& ctx, ExecutionResult* result) {
    if (!result) {
        return kPluginErrorBusinessError;
    }

    // 校验算法名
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

// ===== C ABI 工厂函数 =====

extern "C" {

dcp::IPlugin* DCPCreatePlugin() {
    // 从环境变量或默认路径加载 manifest
    // PluginHost 通过 --manifest_path 传入，但这里我们需要另一种方式
    // 实际上 manifest 信息由框架通过 GetManifest() 获取并在 Handshake 中使用
    // 这里先返回一个带有空 manifest 的实例，框架会通过 GetManifest() 检查
    //
    // 注：对于 dlopen 模式，PluginRuntimeDylib 会通过 GetManifest() 获取插件信息
    // 对于 PluginHost 模式，manifest 由 PluginHostService 统一管理
    dcp::PluginManifest manifest;
    manifest.pluginId = "bellhop";
    manifest.pluginVersion = "2.0.0";
    manifest.protocolVersion = 2;
    manifest.displayName = "Bellhop Plugin";
    manifest.algorithms = {"bellhop-tl"};
    manifest.defaultTimeoutMs = 120000;

    return new dcp::BellhopPlugin(manifest);
}

void DCPDestroyPlugin(dcp::IPlugin* plugin) {
    delete plugin;
}

}  // extern "C"

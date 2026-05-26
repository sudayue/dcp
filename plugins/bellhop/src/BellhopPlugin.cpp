/**
 * @file BellhopPlugin.cpp
 * @brief Bellhop 插件 IPlugin 实现
 *
 * 包含 RunBellhopCompute 算法内核和 IPlugin 接口实现。
 * 统一封装 bhc_interface 完整调用链：JSON 解析 → 线程池配置 → run() → export_result → 验证输出。
 */

#include "BellhopPlugin.h"

#include <filesystem>
#include <iostream>
#include <memory>
#include <thread>

#include "bhc_interface.h"
#include "ThreadPool.h"
#include "plugin/PluginConstants.h"
#include "utils/uuid.h"

namespace dcp {

// ===== 算法内核 =====

// 执行操作并捕获异常，打印错误日志后返回错误码。
// 用于替代重复的 try-catch 样板，同时确保异常信息不丢失。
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

// 线程池插件级复用，由 Initialize() 创建。注意 bhc_interface::run() 内部调用
// threadPool->wait_completion()，该调用等待池中所有任务完成。若多路并发 Execute，
// A 请求的 wait_completion 会等至 B 请求的任务也完成后才返回，造成请求间相互等
// 待。对于批量离线计算（单作业串行）场景无影响；若要支持高并发实时计算，需改动
// 算法库改用 future-based 等待。
static int RunBellhopCompute(const std::string& payloadJson,
                             const std::string& outputDir,
                             ThreadPool& threadPool,
                             std::string* outputPath,
                             std::string* outputFilename) {
    const std::string runId = generate_uuid_v4();

    bhc_interface iface;

    if (int rc = TryCall("JSON parse", kPluginErrorAlgorithmInput,
                         [&] { iface.from_json_string(payloadJson); }))
        return rc;

    int numThreads = iface.getNumThreads();
    if (numThreads <= 0) {
        numThreads = 1;
    }
    iface.setThreadPool(threadPool);

    if (int rc = TryCall("run", kPluginErrorAlgorithmRuntime,
                         [&] { iface.run(); }))
        return rc;

    const std::filesystem::path basePath =
        std::filesystem::path(outputDir) / runId;
    if (int rc = TryCall("export result", kPluginErrorAlgorithmOutput,
                         [&] { iface.export_result(basePath.string()); }))
        return rc;

    const std::filesystem::path tlPath(basePath.string() + "_tlt.txt");
    if (!std::filesystem::is_regular_file(tlPath)) {
        std::cerr << "[BellhopPlugin] output file not found: " << tlPath << std::endl;
        return kPluginErrorAlgorithmOutput;
    }

    *outputPath = tlPath.string();
    *outputFilename = tlPath.filename().string();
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
    m_baseOutputDir = m_manifest.outputDir.empty()
                          ? (std::filesystem::path(m_manifest.packageDir) / "output").string()
                          : m_manifest.outputDir;

    std::error_code ec;
    std::filesystem::create_directories(m_baseOutputDir, ec);
    if (ec) {
        std::cerr << "[BellhopPlugin] Initialize: failed to create output dir: "
                  << m_baseOutputDir << " - " << ec.message() << std::endl;
        return kPluginErrorAlgorithmRuntime;
    }

    const size_t poolSize = static_cast<size_t>(std::thread::hardware_concurrency());
    m_threadPool = std::make_unique<ThreadPool>(poolSize > 0 ? poolSize : 1);
    return kPluginErrorOk;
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

    // ctx.outputDir（Worker 下发）优先；为空时回退到 Initialize 设置的目录（Standalone 模式）
    const std::string& outputDir = ctx.outputDir.empty() ? m_baseOutputDir : ctx.outputDir;

    std::string outputPath;
    std::string outputFilename;
    const int rc = RunBellhopCompute(ctx.payloadJson, outputDir, *m_threadPool,
                                     &outputPath, &outputFilename);
    if (rc != kPluginErrorOk) {
        result->code = rc;
        result->message = "bellhop compute failed with code " + std::to_string(rc);
        return rc;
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

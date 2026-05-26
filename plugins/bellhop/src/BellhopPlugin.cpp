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

int BellhopPlugin::RunBellhopCompute(const std::string& payloadJson,
                                     std::string& outputPath) {
    // outputPath 此时为输出目录，在其下生成固定文件名，确保结果在目录内（Worker 校验需要）
    bhc_interface iface;

    if (int rc = TryCall("JSON parse", kPluginErrorAlgorithmInput, [&] { iface.from_json_string(payloadJson); }))
        return rc;

    int numThreads = iface.getNumThreads();
    if (numThreads <= 0) {
        numThreads = 1;
    }
    iface.setThreadPool(*m_threadPool);

    if (int rc = TryCall("run", kPluginErrorAlgorithmRuntime, [&] { iface.run(); }))
        return rc;

    const std::filesystem::path prefix =
        std::filesystem::path(outputPath) / "result";
    if (int rc = TryCall("export result", kPluginErrorAlgorithmOutput,
                         [&] { iface.export_result(prefix.string()); }))
        return rc;

    // 根据入参中的运行模式确定输出文件后缀，不猜测、不回退
    std::string suffix;
    try {
        auto j = bhc_json::parse(payloadJson);
        const std::string runType = j.value("RunType", "Coherent");
        if (runType == "Ray") {
            suffix = "_ray.txt";
        } else if (runType == "EigenRay") {
            suffix = "_eigenray.txt";
        } else if (runType == "Arrivals") {
            suffix = ".arr";
        } else if (runType == "Coherent" || runType == "Incoherent" || runType == "SemiCoherent") {
            bool outpres = j.value("is_outpres", false);
            suffix = outpres ? "_PRe.txt" : "_tlt.txt";
        } else {
            std::cerr << "[BellhopPlugin] unknown RunType: " << runType << std::endl;
            return kPluginErrorAlgorithmInput;
        }
    } catch (...) {
        std::cerr << "[BellhopPlugin] failed to parse RunType from payload" << std::endl;
        return kPluginErrorAlgorithmInput;
    }

    outputPath = prefix.string() + suffix;
    if (!std::filesystem::is_regular_file(outputPath)) {
        std::cerr << "[BellhopPlugin] output file not found: " << outputPath << std::endl;
        return kPluginErrorAlgorithmOutput;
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

    // 线程池插件级复用，避免每次计算创建/销毁线程的开销。
    // 注意 bhc_interface::run() 调用 wait_completion() 等待池中所有任务完成，
    // 多路并发 Execute 时会互相等待。批量离线场景无影响，高并发需算法库配合改造。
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

    std::string outputPath = outputDir;  // 输入：输出基础目录
    const int rc = RunBellhopCompute(ctx.payloadJson, outputPath);
    // outputPath 现在为结果文件完整路径
    if (rc != kPluginErrorOk) {
        result->code = rc;
        result->message = "bellhop compute failed with code " + std::to_string(rc);
        return rc;
    }

    result->code = kPluginErrorOk;
    result->message = "ok";
    result->resultType = "file_ref";
    result->resultPath = outputPath;
    result->resultFilename = std::filesystem::path(outputPath).filename().string();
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

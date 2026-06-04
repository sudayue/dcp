/**
 * @file GenericDylibPlugin.cpp
 * @brief 通用动态库插件 — 根据 model_info.json 自举，dlopen/dlsym 算法 .so
 *
 * 新插件接入：
 *   1. 创建目录，放入 model_info.json + lib/<算法>.so + include/<算法>.h
 *   2. dcp_plugin/CMakeLists.txt：
 *        include(.../dcp_plugin_helpers.cmake)
 *        dcp_configure_plugin()          # 真实模式
 *        dcp_configure_plugin(MOCK)      # mock 模式（x86_64 开发测试）
 *   3. cmake -DDCP_PLUGIN_DIRECTORIES="plugins/<name>/dcp_plugin" ..
 *
 * 运行时流程：
 *   构造 → 读 plugin_info.txt → 填充 PluginManifest
 *   Initialize → dlopen 算法 .so → dlsym 入口函数（函数名从 model_info.json 读取）
 *   Execute → 调用入口函数(input_json) → output_json
 *   析构 → dlclose
 */

#include "GenericDylibPlugin.h"

#include <dlfcn.h>

#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

#include "plugin/PluginConstants.h"
#include "plugin/PluginUtils.h"
#include "utils/log.h"

namespace dcp {
namespace {

// 读取文件内容
std::string ReadFile(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return {};
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

// 解析 plugin_info.txt（CMake 生成的简单 key=value 文件）
// 格式: plugin_id=demo_model
//       algorithms=demo_model-tl
void ParsePluginInfo(const std::string& text, PluginManifest& m) {
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        if (line.empty() || line[0] == '#') continue;
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        std::string value = line.substr(eq + 1);
        if (key == "plugin_id") {
            m.pluginId = value;
        } else if (key == "algorithms") {
            // 逗号分隔
            size_t start = 0;
            while (start < value.size()) {
                auto comma = value.find(',', start);
                m.algorithms.push_back(value.substr(start, comma - start));
                start = (comma == std::string::npos) ? value.size() : comma + 1;
            }
        }
    }
}

}  // namespace

// ===== GenericDylibPlugin 实现 =====

GenericDylibPlugin::GenericDylibPlugin(const std::string& pluginBaseDir)
    : m_pluginBaseDir(pluginBaseDir) {
    // 从 CMake 生成的 plugin_info.txt 读取 pluginId / algorithms
    std::string infoText = ReadFile(pluginBaseDir + "/plugin_info.txt");
    if (!infoText.empty()) {
        ParsePluginInfo(infoText, m_manifest);
    }

    // 从 model_info.json 补充算法库信息（解析结果缓存到 m_modelInfo 供 Initialize 复用）
    // TODO: dlopen 模式下未计算 model_id 或注册到 PluginMetaStore。
    //       当前 ZIP 插件均走 PluginHost 外部进程路径，dlopen 路径暂不适用。
    std::string json = ReadFile(pluginBaseDir + "/model_info.json");
    if (!json.empty()) {
        try {
            m_modelInfo = nlohmann::json::parse(json);

            // 基本字段
            // pluginId 优先取 plugin_info.txt；不存在时从 model_info.json 的 name 推导
            if (m_manifest.pluginId.empty()) {
                std::string rawName = m_modelInfo.value("name", "");
                m_manifest.pluginId = rawName.empty() ? "unknown" : DerivePluginId(rawName);
            }
            std::string version = m_modelInfo.value("version", "1.0");
            if (!version.empty() && (version[0] == 'V' || version[0] == 'v')) {
                version = version.substr(1);
            }
            m_manifest.pluginVersion = version;

            m_manifest.displayName = m_modelInfo.value("institution", m_modelInfo.value("name", "unknown"));

            // 算法库文件名
            m_manifest.library = m_modelInfo.value("dynamic_link_lib_name", "");

            // function 数组 → algorithms（仅在 plugin_info.txt 未设置时使用）
            if (m_manifest.algorithms.empty() && m_modelInfo.contains("function")
                && m_modelInfo["function"].is_array()) {
                for (const auto& func : m_modelInfo["function"]) {
                    m_manifest.algorithms.push_back(
                        DeriveAlgorithmFromFunction(func.get<std::string>(), m_manifest.pluginId));
                }
            }
            if (m_manifest.algorithms.empty()) {
                m_manifest.algorithms.push_back(m_manifest.pluginId);
            }
        } catch (const std::exception& e) {
            ERRLOG("[GenericDylibPlugin] JSON parse error: %s", e.what());
        }
    }

    m_manifest.pluginBaseDir = pluginBaseDir;
    m_manifest.protocolVersion = kPluginProtocolVersion;
    m_manifest.enabled = true;
    m_manifest.defaultTimeoutMs = kDefaultPluginTimeoutMs;
    m_manifest.numThreads = 4;
    m_manifest.maxResultSizeMb = 0;
}

GenericDylibPlugin::~GenericDylibPlugin() {
    if (m_dlHandle) {
        dlclose(m_dlHandle);
        m_dlHandle = nullptr;
    }
}

const PluginManifest& GenericDylibPlugin::GetManifest() const {
    return m_manifest;
}

int GenericDylibPlugin::Initialize() {
    if (m_initialized) return kPluginErrorOk;

    // dlopen 算法库
    std::string libPath = m_pluginBaseDir + "/lib/" + m_manifest.library;
    m_dlHandle = dlopen(libPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!m_dlHandle) {
        ERRLOG("[GenericDylibPlugin] dlopen failed: %s (%s)", libPath.c_str(), dlerror());
        return kPluginErrorAlgorithmRuntime;
    }

    // dlsym 算法入口函数（复用构造时缓存的 m_modelInfo，避免重复 I/O）
    std::string funcName;
    if (!m_modelInfo.is_null()) {
        try {
            funcName = m_modelInfo.value("calc_function_name", "");
        } catch (const std::exception& e) {
            ERRLOG("[GenericDylibPlugin] Failed to extract calc_function_name from model_info.json: %s",
                   e.what());
        } catch (...) {
            ERRLOG("[GenericDylibPlugin] Failed to extract calc_function_name from model_info.json: unknown exception");
        }
    }
    if (funcName.empty()) {
        ERRLOG("[GenericDylibPlugin] calc_function_name not found");
        dlclose(m_dlHandle);
        m_dlHandle = nullptr;
        return kPluginErrorAlgorithmRuntime;
    }

    m_calcFunc = reinterpret_cast<CalcFunc>(dlsym(m_dlHandle, funcName.c_str()));
    if (!m_calcFunc) {
        ERRLOG("[GenericDylibPlugin] dlsym failed: %s (%s)", funcName.c_str(), dlerror());
        dlclose(m_dlHandle);
        m_dlHandle = nullptr;
        return kPluginErrorAlgorithmRuntime;
    }

    m_initialized = true;
    return kPluginErrorOk;
}

int GenericDylibPlugin::Execute(const ExecutionContext& ctx, ExecutionResult* result) {
    if (!result) return kPluginErrorBusinessError;
    if (!m_initialized || !m_calcFunc) {
        result->code = kPluginErrorAlgorithmRuntime;
        result->message = "plugin not initialized";
        return kPluginErrorAlgorithmRuntime;
    }

    // 校验算法名
    bool algoValid = false;
    for (const auto& algo : m_manifest.algorithms) {
        if (algo == ctx.algorithm) { algoValid = true; break; }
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

    std::string output;
    try {
        int rc = m_calcFunc(ctx.payloadJson, output);
        if (rc != 0) {
            result->code = kPluginErrorAlgorithmRuntime;
            result->message = "algorithm returned error code " + std::to_string(rc);
            return kPluginErrorAlgorithmRuntime;
        }
    } catch (const std::exception& e) {
        ERRLOG("[GenericDylibPlugin] computation failed: %s", e.what());
        result->code = kPluginErrorAlgorithmRuntime;
        result->message = std::string("computation failed: ") + e.what();
        return kPluginErrorAlgorithmRuntime;
    } catch (...) {
        ERRLOG("[GenericDylibPlugin] computation failed: unknown exception");
        result->code = kPluginErrorAlgorithmRuntime;
        result->message = "computation failed: unknown exception";
        return kPluginErrorAlgorithmRuntime;
    }

    result->code = kPluginErrorOk;
    result->message = "ok";
    result->result = std::move(output);
    return kPluginErrorOk;
}

bool GenericDylibPlugin::IsHealthy() const {
    return m_initialized && m_calcFunc != nullptr;
}

}  // namespace dcp

// ===== C ABI 工厂 =====

extern "C" {

dcp::IPlugin* DCPCreatePlugin(const dcp::PluginManifest* manifest) {
    if (!manifest || manifest->pluginBaseDir.empty()) {
        ERRLOG("DCPCreatePlugin: null manifest or empty pluginBaseDir");
        return nullptr;
    }
    return new dcp::GenericDylibPlugin(manifest->pluginBaseDir);
}

void DCPDestroyPlugin(dcp::IPlugin* plugin) {
    delete plugin;
}

}  // extern "C"

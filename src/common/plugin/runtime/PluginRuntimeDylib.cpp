/**
 * @file PluginRuntimeDylib.cpp
 * @brief dlopen 插件运行时实现
 */

#include "PluginRuntimeDylib.h"

#include <dlfcn.h>

#include "algorithm/AlgorithmRegistry.h"
#include "plugin/PluginConstants.h"
#include "utils/log.h"

namespace dcp {

PluginRuntimeDylib::~PluginRuntimeDylib() {
    StopAll();
}

bool PluginRuntimeDylib::LoadFromDirectory(const std::string& pluginRootDir) {
    StopAll();

    std::vector<std::string> errors;
    auto manifests = DiscoverPluginManifests(pluginRootDir, &errors);
    for (const auto& error : errors) {
        WARNLOG("Plugin manifest skipped: %s", error.c_str());
    }

    // 仅加载含 library 字段的插件包
    std::vector<std::unique_ptr<LoadedPlugin>> plugins;
    std::unordered_map<std::string, LoadedPlugin*> algorithmIndex;

    for (const auto& manifest : manifests) {
        if (!manifest.hasLibrary) {
            continue;
        }

        auto loaded = std::make_unique<LoadedPlugin>();
        if (!LoadSinglePlugin(manifest, loaded.get())) {
            WARNLOG("Failed to load plugin library: plugin=%s", manifest.pluginId.c_str());
            continue;
        }

        // 检查算法名全局唯一
        bool duplicated = false;
        for (const auto& algorithm : loaded->manifest.algorithms) {
            if (algorithmIndex.count(algorithm) > 0) {
                duplicated = true;
                WARNLOG("Duplicate algorithm '%s', skipping plugin %s",
                        algorithm.c_str(), loaded->manifest.pluginId.c_str());
                break;
            }
        }
        if (duplicated) {
            continue;
        }

        for (const auto& algorithm : loaded->manifest.algorithms) {
            algorithmIndex[algorithm] = loaded.get();
        }
        INFOLOG("Plugin library loaded: plugin=%s", loaded->manifest.pluginId.c_str());
        plugins.push_back(std::move(loaded));
    }

    // 无 dlopen 插件时回退到 AlgorithmRegistry（向后兼容静态注册模式）
    if (algorithmIndex.empty()) {
        auto registryAlgorithms = AlgorithmRegistry::Instance().ListAlgorithms();
        if (registryAlgorithms.empty()) {
            WARNLOG("No plugin libraries loaded from: %s", pluginRootDir.c_str());
            return false;
        }
        INFOLOG("No dlopen plugins found, falling back to AlgorithmRegistry (%zu algorithms)",
                registryAlgorithms.size());
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_plugins = std::move(plugins);
    m_algorithmIndex = std::move(algorithmIndex);
    m_cachedAlgorithmList.clear();
    m_cachedAlgorithmList.reserve(m_algorithmIndex.size());
    for (const auto& [name, plugin] : m_algorithmIndex) {
        m_cachedAlgorithmList.push_back(name);
    }
    return true;
}

void PluginRuntimeDylib::StopAll() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_algorithmIndex.clear();
    m_cachedAlgorithmList.clear();
    // 按加载的逆序析构（先析构 IPlugin，再 dlclose）
    for (auto it = m_plugins.rbegin(); it != m_plugins.rend(); ++it) {
        if ((*it)->plugin) {
            (*it)->plugin.reset();  // 调用 DestroyPluginFunc
        }
        if ((*it)->dlHandle) {
            dlclose((*it)->dlHandle);
        }
    }
    m_plugins.clear();
}

bool PluginRuntimeDylib::HasAlgorithm(const std::string& algorithm) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_algorithmIndex.empty()) {
        return m_algorithmIndex.count(algorithm) > 0;
    }
    return AlgorithmRegistry::Instance().HasAlgorithm(algorithm);
}

std::vector<std::string> PluginRuntimeDylib::ListAlgorithms() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_cachedAlgorithmList.empty()) {
        return m_cachedAlgorithmList;
    }
    return AlgorithmRegistry::Instance().ListAlgorithms();
}

bool PluginRuntimeDylib::Execute(const google::protobuf::Message* request,
                                 google::protobuf::Message* response) {
    if (!request || !response) {
        return false;
    }

    auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);

    const std::string& algorithm = pluginReq->algorithm();

    LoadedPlugin* loaded = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_algorithmIndex.find(algorithm);
        if (it != m_algorithmIndex.end()) {
            loaded = it->second;
        }
    }

    if (loaded != nullptr) {
        if (!loaded->plugin) {
            pluginResp->set_code(kPluginErrorTransportError);
            pluginResp->set_message("plugin instance not available");
            return false;
        }

        // protobuf → ExecutionContext 桥接
        ExecutionContext ctx;
        ctx.requestId = pluginReq->request_id();
        ctx.algorithm = pluginReq->algorithm();
        ctx.payloadJson = pluginReq->payload_json();
        ctx.timeoutMs = pluginReq->timeout_ms();
        ctx.outputDir = pluginReq->output_dir();

        ExecutionResult execResult;
        const int rc = loaded->plugin->Execute(ctx, &execResult);
        if (rc != 0 && execResult.code == 0) {
            execResult.code = rc;
        }

        // ExecutionResult → protobuf 桥接
        pluginResp->set_code(execResult.code);
        pluginResp->set_message(execResult.message);

        auto* algoResult = pluginResp->mutable_result();
        if (execResult.resultType == "file_ref") {
            algoResult->set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
        } else if (execResult.resultType == "text") {
            algoResult->set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_TEXT);
        } else {
            algoResult->set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_JSON);
        }
        algoResult->set_result_data(execResult.resultData);
        algoResult->set_result_filename(execResult.resultFilename);
        algoResult->set_result_path(execResult.resultPath);
        return true;
    }

    // 回退到 AlgorithmRegistry（静态注册模式）
    auto info = AlgorithmRegistry::Instance().GetAlgorithm(algorithm);
    if (!info.has_value()) {
        pluginResp->set_code(kPluginErrorUnknownAlgorithm);
        pluginResp->set_message("unknown algorithm: " + algorithm);
        return false;
    }
    return info->execute(request, response) == 0;
}

bool PluginRuntimeDylib::LoadSinglePlugin(const PluginManifest& manifest, LoadedPlugin* out) {
    if (!manifest.hasLibrary || manifest.libraryPath.empty()) {
        return false;
    }

    void* handle = dlopen(manifest.libraryPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        WARNLOG("dlopen failed for %s: %s", manifest.libraryPath.c_str(), dlerror());
        return false;
    }

    auto createFn = reinterpret_cast<CreatePluginFunc>(dlsym(handle, "DCPCreatePlugin"));
    if (!createFn) {
        WARNLOG("dlsym DCPCreatePlugin failed for %s: %s",
                manifest.libraryPath.c_str(), dlerror());
        dlclose(handle);
        return false;
    }

    auto destroyFn = reinterpret_cast<DestroyPluginFunc>(dlsym(handle, "DCPDestroyPlugin"));
    if (!destroyFn) {
        WARNLOG("dlsym DCPDestroyPlugin failed for %s: %s",
                manifest.libraryPath.c_str(), dlerror());
        dlclose(handle);
        return false;
    }

    IPlugin* pluginPtr = createFn(&manifest);
    if (!pluginPtr) {
        WARNLOG("DCPCreatePlugin returned nullptr for %s", manifest.libraryPath.c_str());
        dlclose(handle);
        return false;
    }

    int initRc = pluginPtr->Initialize();
    if (initRc != 0) {
        WARNLOG("plugin Initialize failed for %s: rc=%d", manifest.libraryPath.c_str(), initRc);
        destroyFn(pluginPtr);
        dlclose(handle);
        return false;
    }

    out->manifest = manifest;
    out->dlHandle = handle;
    out->plugin = std::unique_ptr<IPlugin, DestroyPluginFunc>(pluginPtr, destroyFn);
    return true;
}

}  // namespace dcp

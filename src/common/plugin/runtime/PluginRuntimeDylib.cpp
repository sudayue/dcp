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
    std::vector<std::shared_ptr<LoadedPlugin>> plugins;
    std::unordered_map<std::string, std::shared_ptr<LoadedPlugin>> algorithmIndex;

    for (const auto& manifest : manifests) {
        if (!manifest.hasLibrary) {
            continue;
        }

        auto loaded = std::make_shared<LoadedPlugin>();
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
            algorithmIndex[algorithm] = loaded;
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

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_plugins = std::move(plugins);
    m_algorithmIndex = std::move(algorithmIndex);
    m_cachedAlgorithmList = BuildAlgorithmList(m_algorithmIndex);
    return true;
}

void PluginRuntimeDylib::StopAll() {
    std::lock_guard<bthread::Mutex> lock(m_mutex);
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
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (!m_algorithmIndex.empty()) {
        return m_algorithmIndex.count(algorithm) > 0;
    }
    return AlgorithmRegistry::Instance().HasAlgorithm(algorithm);
}

std::vector<std::string> PluginRuntimeDylib::ListAlgorithms() const {
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (!m_cachedAlgorithmList.empty()) {
        return m_cachedAlgorithmList;
    }
    return AlgorithmRegistry::Instance().ListAlgorithms();
}

bool PluginRuntimeDylib::Execute(const dcp::plugin::v1::PluginExecuteRequest* pluginReq,
                                 dcp::plugin::v1::PluginExecuteResponse* pluginResp) {
    if (!pluginReq || !pluginResp) {
        ERRLOG("PluginRuntimeDylib::Execute: null request or response pointer");
        return false;
    }

    // 解析有效算法名：优先使用请求中的 algorithm 字段，
    // 若为空则从 plugin_id 或已加载的唯一算法推导
    std::string effectiveAlgorithm = pluginReq->algorithm();
    if (effectiveAlgorithm.empty()) {
        std::lock_guard<bthread::Mutex> lock(m_mutex);

        // 1. 按 plugin_id 查找
        if (!pluginReq->plugin_id().empty()) {
            for (const auto& p : m_plugins) {
                if (p->manifest.pluginId == pluginReq->plugin_id()) {
                    if (!p->manifest.algorithms.empty()) {
                        effectiveAlgorithm = p->manifest.algorithms[0];
                        INFOLOG("PluginRuntimeDylib: resolved algorithm '%s' from plugin_id '%s'",
                                effectiveAlgorithm.c_str(), pluginReq->plugin_id().c_str());
                    }
                    break;
                }
            }
        }

        // 2. 仅加载了一个算法时，直接使用
        if (effectiveAlgorithm.empty() && m_cachedAlgorithmList.size() == 1) {
            effectiveAlgorithm = m_cachedAlgorithmList[0];
            INFOLOG("PluginRuntimeDylib: resolved algorithm '%s' (only algorithm loaded)",
                    effectiveAlgorithm.c_str());
        }
    }

    const std::string& algorithm = effectiveAlgorithm;

    if (algorithm.empty()) {
        pluginResp->set_code(kPluginErrorUnknownAlgorithm);
        pluginResp->set_message("algorithm not specified and could not be resolved from plugin_id");
        return false;
    }

    // 持有 shared_ptr 引用，防止 UnloadPlugin 并发销毁
    std::shared_ptr<LoadedPlugin> loaded;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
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

        ExecutionResult execResult;
        const int rc = loaded->plugin->Execute(ctx, &execResult);
        if (rc != 0 && execResult.code == 0) {
            execResult.code = rc;
        }

        // ExecutionResult → protobuf 桥接
        pluginResp->set_code(execResult.code);
        pluginResp->set_message(execResult.message);

        auto* algoResult = pluginResp->mutable_result();
        algoResult->set_result(execResult.result);
        return true;
    }

    // 回退到 AlgorithmRegistry（静态注册模式）
    auto info = AlgorithmRegistry::Instance().GetAlgorithm(algorithm);
    if (!info.has_value()) {
        pluginResp->set_code(kPluginErrorUnknownAlgorithm);
        pluginResp->set_message("unknown algorithm: " + algorithm);
        return false;
    }
    return info->execute(pluginReq, pluginResp) == 0;
}

// 旧路径：standalone 模式进程内 dlopen 加载插件 .so
// 当前架构插件通过 dcp_PluginHost 独立进程运行，此方法生产环境不会被调用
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

bool PluginRuntimeDylib::LoadPlugin(const std::string& pluginDir, PluginInfo* info) {
    PluginManifest manifest;
    std::string error;
    if (!LoadPluginManifest(pluginDir, &manifest, &error)) {
        ERRLOG("LoadPlugin: failed to load manifest from %s: %s", pluginDir.c_str(), error.c_str());
        return false;
    }
    if (!manifest.hasLibrary) {
        ERRLOG("LoadPlugin: manifest has no library field: %s", pluginDir.c_str());
        return false;
    }

    auto loaded = std::make_shared<LoadedPlugin>();
    if (!LoadSinglePlugin(manifest, loaded.get())) {
        ERRLOG("LoadPlugin: failed to load %s", manifest.libraryPath.c_str());
        return false;
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);

    // 检查 plugin_id 重复
    for (const auto& existing : m_plugins) {
        if (existing->manifest.pluginId == manifest.pluginId) {
            ERRLOG("LoadPlugin: plugin_id '%s' already loaded", manifest.pluginId.c_str());
            return false;
        }
    }
    // 检查算法名重复
    for (const auto& algorithm : loaded->manifest.algorithms) {
        if (m_algorithmIndex.count(algorithm) > 0) {
            ERRLOG("LoadPlugin: algorithm '%s' conflicts with existing plugin '%s'",
                   algorithm.c_str(), m_algorithmIndex[algorithm]->manifest.pluginId.c_str());
            return false;
        }
    }

    // 注册
    for (const auto& algorithm : loaded->manifest.algorithms) {
        m_algorithmIndex[algorithm] = loaded;
    }
    INFOLOG("Plugin loaded at runtime: plugin=%s algorithms=%zu",
            manifest.pluginId.c_str(), manifest.algorithms.size());
    m_plugins.push_back(loaded);
    m_cachedAlgorithmList = BuildAlgorithmList(m_algorithmIndex);

    // 填充输出信息（避免调用方二次查询，消除竞态）
    if (info) {
        info->pluginId = manifest.pluginId;
        info->pluginVersion = manifest.pluginVersion;
        info->displayName = manifest.displayName;
        info->algorithms = manifest.algorithms;
    }
    return true;
}

bool PluginRuntimeDylib::UnloadPlugin(const std::string& pluginId) {
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    for (auto it = m_plugins.begin(); it != m_plugins.end(); ++it) {
        if ((*it)->manifest.pluginId == pluginId) {
            // 从算法索引移除（新请求不再路由到此插件）
            for (const auto& algorithm : (*it)->manifest.algorithms) {
                m_algorithmIndex.erase(algorithm);
            }
            INFOLOG("Plugin unloaded at runtime: plugin=%s", pluginId.c_str());
            // 从列表移除 → shared_ptr 引用计数减 1
            // 若 Execute 正持有引用，LoadedPlugin 会等 Execute 返回后才析构
            m_plugins.erase(it);
            m_cachedAlgorithmList = BuildAlgorithmList(m_algorithmIndex);
            return true;
        }
    }
    WARNLOG("UnloadPlugin: plugin_id '%s' not found", pluginId.c_str());
    return false;
}

std::vector<PluginInfo> PluginRuntimeDylib::ListLoadedPlugins() const {
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    std::vector<PluginInfo> result;
    result.reserve(m_plugins.size());
    for (const auto& loaded : m_plugins) {
        PluginInfo info;
        info.pluginId = loaded->manifest.pluginId;
        info.pluginVersion = loaded->manifest.pluginVersion;
        info.displayName = loaded->manifest.displayName;
        info.algorithms = loaded->manifest.algorithms;
        result.push_back(std::move(info));
    }
    return result;
}

}  // namespace dcp

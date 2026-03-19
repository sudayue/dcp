/**
 * @file PluginLoader.cpp
 * @brief 算法插件动态加载器实现
 */

#include "plugin/PluginLoader.h"

#include <dlfcn.h>
#include <filesystem>

#include "plugin/DcpPluginApi.h"
#include "utils/log.h"

namespace dcp {

PluginLoader::~PluginLoader() {
    for (auto& [name, ph] : m_plugins) {
        if (ph.handle) {
            dlclose(ph.handle);
            ph.handle = nullptr;
        }
    }
    m_plugins.clear();
}

bool PluginLoader::LoadFromDirectory(const std::string& pluginDir) {
    if (!std::filesystem::is_directory(pluginDir)) {
        ERRLOG("Plugin directory does not exist: %s", pluginDir.c_str());
        return false;
    }

    int loaded = 0;
    for (const auto& entry : std::filesystem::directory_iterator(pluginDir)) {
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() != ".so") continue;

        const std::string soPath = entry.path().string();

        void* handle = dlopen(soPath.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!handle) {
            WARNLOG("dlopen failed for %s: %s", soPath.c_str(), dlerror());
            continue;
        }

        // Resolve required symbols
        auto versionFn = reinterpret_cast<int(*)()>(dlsym(handle, "dcp_plugin_api_version"));
        auto nameFn    = reinterpret_cast<const char*(*)()>(dlsym(handle, "dcp_plugin_name"));
        auto computeFn = reinterpret_cast<int(*)(const char*, int, char**, int*)>(
            dlsym(handle, "dcp_plugin_compute"));
        auto freeFn    = reinterpret_cast<void(*)(char*)>(dlsym(handle, "dcp_plugin_free"));

        if (!versionFn || !nameFn || !computeFn || !freeFn) {
            WARNLOG("Plugin %s missing required symbols, skipping", soPath.c_str());
            dlclose(handle);
            continue;
        }

        int version = versionFn();
        if (version != DCP_PLUGIN_API_VERSION) {
            WARNLOG("Plugin %s version mismatch: got %d, expected %d",
                    soPath.c_str(), version, DCP_PLUGIN_API_VERSION);
            dlclose(handle);
            continue;
        }

        const char* pluginName = nameFn();
        if (!pluginName || pluginName[0] == '\0') {
            WARNLOG("Plugin %s returned empty name, skipping", soPath.c_str());
            dlclose(handle);
            continue;
        }

        std::string nameStr(pluginName);
        if (m_plugins.count(nameStr)) {
            WARNLOG("Duplicate plugin name '%s' from %s, skipping", nameStr.c_str(), soPath.c_str());
            dlclose(handle);
            continue;
        }

        // Optional symbols
        auto mergeFn = reinterpret_cast<int(*)(const char**, int, char**, int*)>(
            dlsym(handle, "dcp_plugin_merge"));
        auto mergePolicyFn = reinterpret_cast<const char*(*)()>(
            dlsym(handle, "dcp_plugin_merge_policy"));
        auto resultExtensionFn = reinterpret_cast<const char*(*)()>(
            dlsym(handle, "dcp_plugin_result_extension"));

        PluginHandle ph;
        ph.handle            = handle;
        ph.name              = nameStr;
        ph.computeFn         = computeFn;
        ph.freeFn            = freeFn;
        ph.mergeFn           = mergeFn;
        ph.mergePolicyFn     = mergePolicyFn;
        ph.resultExtensionFn = resultExtensionFn;

        m_plugins[nameStr] = ph;
        ++loaded;
        INFOLOG("Loaded plugin: name=%s, path=%s, merge=%s",
                nameStr.c_str(), soPath.c_str(), mergeFn ? "yes" : "no");
    }

    INFOLOG("PluginLoader: loaded %d plugin(s) from %s", loaded, pluginDir.c_str());
    return loaded > 0;
}

bool PluginLoader::HasPlugin(const std::string& name) const {
    return m_plugins.count(name) > 0;
}

int PluginLoader::Compute(const std::string& name,
                          const std::string& inputJson,
                          std::string& outputJson) const {
    auto it = m_plugins.find(name);
    if (it == m_plugins.end()) {
        ERRLOG("PluginLoader::Compute: plugin not found: %s", name.c_str());
        return -1;
    }

    const PluginHandle& ph = it->second;
    char* outBuf = nullptr;
    int outLen = 0;

    int rc = ph.computeFn(inputJson.data(), static_cast<int>(inputJson.size()),
                          &outBuf, &outLen);
    if (rc == 0 && outBuf && outLen > 0) {
        outputJson.assign(outBuf, static_cast<size_t>(outLen));
    }
    if (outBuf) {
        ph.freeFn(outBuf);
    }
    return rc;
}

bool PluginLoader::Merge(const std::string& name,
                         const std::vector<std::string>& shardResults,
                         std::string& mergedJson) const {
    auto it = m_plugins.find(name);
    if (it == m_plugins.end()) return false;

    const PluginHandle& ph = it->second;
    if (!ph.mergeFn) return false;

    std::vector<const char*> ptrs;
    ptrs.reserve(shardResults.size());
    for (const auto& s : shardResults) {
        ptrs.push_back(s.c_str());
    }

    char* outBuf = nullptr;
    int outLen = 0;
    int rc = ph.mergeFn(ptrs.data(), static_cast<int>(ptrs.size()), &outBuf, &outLen);
    if (rc == 0 && outBuf && outLen > 0) {
        mergedJson.assign(outBuf, static_cast<size_t>(outLen));
    }
    if (outBuf) {
        ph.freeFn(outBuf);
    }
    return rc == 0;
}

std::vector<std::string> PluginLoader::ListAlgorithms() const {
    std::vector<std::string> result;
    result.reserve(m_plugins.size());
    for (const auto& [name, _] : m_plugins) {
        result.push_back(name);
    }
    return result;
}

std::string PluginLoader::GetMergePolicy(const std::string& name) const {
    auto it = m_plugins.find(name);
    if (it == m_plugins.end()) return "JSON_ARRAY";
    const PluginHandle& ph = it->second;
    if (ph.mergePolicyFn) {
        const char* policy = ph.mergePolicyFn();
        if (policy && policy[0] != '\0') return std::string(policy);
    }
    return "JSON_ARRAY";
}

std::string PluginLoader::GetResultExtension(const std::string& name) const {
    auto it = m_plugins.find(name);
    if (it == m_plugins.end()) return ".json";
    const PluginHandle& ph = it->second;
    if (ph.resultExtensionFn) {
        const char* ext = ph.resultExtensionFn();
        if (ext && ext[0] != '\0') return std::string(ext);
    }
    return ".json";
}

}  // namespace dcp

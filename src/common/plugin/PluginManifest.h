/**
 * @file PluginManifest.h
 * @brief 插件包 manifest 解析
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_MANIFEST_H
#define DCP_COMMON_PLUGIN_PLUGIN_MANIFEST_H

#include <string>
#include <vector>

namespace dcp {

struct PluginManifest {
    std::string pluginId;
    std::string pluginVersion;
    int protocolVersion = 0;
    std::string displayName;
    std::string entry;
    std::vector<std::string> algorithms;
    int defaultTimeoutMs = 30000;
    bool enabled = true;
    std::string packageDir;
    std::string entryPath;
};

bool LoadPluginManifest(const std::string& packageDir, PluginManifest* manifest, std::string* error);
std::vector<PluginManifest> DiscoverPluginManifests(const std::string& pluginRootDir,
                                                    std::vector<std::string>* errors);

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_MANIFEST_H

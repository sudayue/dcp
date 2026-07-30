/**
 * @file PluginManifestLoader.h
 * @brief plugin.yaml 解析（dcp_plugin_host 内部）
 *
 * LoadPluginManifest 加载单个插件包的 plugin.yaml 并校验 library 文件存在。
 * 仅 dcp_plugin_host 在源码构建插件路径下使用；ZIP 插件不经此路径（由 dcp_model_host 解析）。
 */

#ifndef DCP_PLUGIN_HOST_PLUGIN_MANIFEST_LOADER_H
#define DCP_PLUGIN_HOST_PLUGIN_MANIFEST_LOADER_H

#include <string>

#include "plugins/IPlugin.h"

namespace dcp {

/**
 * 从 pluginBaseDir/plugin.yaml 加载清单并校验 library 文件存在。
 * @param pluginBaseDir 插件包根目录（plugin.yaml 所在目录）
 * @param manifest 成功时写入解析结果（含 pluginBaseDir、libraryPath）
 * @param pluginName 成功时写入 plugin.db 使用的稳定 Host 包名
 * @param error 失败时人类可读原因
 * @return manifest/error 非空指针且文件合法时返回 true
 */
bool LoadPluginManifest(const std::string& pluginBaseDir, PluginManifest* manifest, std::string* pluginName,
                        std::string* error);

}  // namespace dcp

#endif  // DCP_PLUGIN_HOST_PLUGIN_MANIFEST_LOADER_H

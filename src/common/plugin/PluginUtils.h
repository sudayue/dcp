/**
 * @file PluginUtils.h
 * @brief 插件运行时工具 — zip 解压、plugin.yaml 自动生成
 *
 * 供 MasterServiceImpl 在收到 LoadPlugin 请求时调用的辅助函数。
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_UTILS_H
#define DCP_COMMON_PLUGIN_PLUGIN_UTILS_H

#include <string>

namespace dcp {

/// 插件提取结果
struct PluginExtractResult {
    bool ok = false;
    std::string extractedDir;   ///< 成功时：解压后的插件目录绝对路径
    std::string error;          ///< 失败时：错误描述
};

/**
 * @brief 解压插件 zip 到 pluginDir，生成 plugin.yaml + plugin_info.txt
 *
 * 1. 从 zip 中读取 model_info.json，提取全部字段
 * 2. 解压到 pluginDir 下（自动检测 zip 顶层目录结构）
 * 3. 生成 plugin.yaml（library 指向 genericSoPath）
 * 4. 生成 plugin_info.txt（供 GenericDylibPlugin 初始化）
 */
PluginExtractResult ExtractAndPreparePlugin(const std::string& zipPath,
                                             const std::string& pluginDir,
                                             const std::string& genericSoPath);

/**
 * @brief 根据 model_info.json 中的 name 推导 plugin_id（CamelCase → snake_case）
 *
 * 算法与 CMake 端 dcp_name_to_plugin_id 保持同步。
 */
std::string DerivePluginId(const std::string& name);

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_UTILS_H

/**
 * @file PluginMeta.h
 * @brief ZIP 插件元数据条目（共享数据结构）
 *
 * 仅定义 PluginMeta 结构体，供 common 层（JobExecutor 接口返回类型）与
 * plugin_runtime 层（PluginMetaStore 存储）共用，避免 common 反向依赖
 * plugin_runtime。PluginMetaStore 类本身位于 plugin_runtime 模块。
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_META_H
#define DCP_COMMON_PLUGIN_PLUGIN_META_H

#include <string>

namespace dcp {

/**
 * @brief 插件元数据条目
 */
struct PluginMeta
{
    std::string pluginId;      ///< SHA256(model_info.json)[:12]
    int id = -1;               ///< catalog JSON models[].id（如 5），无 catalog 时 -1
    std::string modelInfoJson; ///< model_info.json 原文（JSON 字符串）

    PluginMeta() = default;
    PluginMeta(std::string pid, int i, std::string json)
        : pluginId(std::move(pid)), id(i), modelInfoJson(std::move(json)) {}
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_META_H

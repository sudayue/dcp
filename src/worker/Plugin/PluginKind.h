/**
 * @file PluginKind.h
 * @brief 插件类型领域定义
 */

#ifndef DCP_WORKER_PLUGIN_MANAGER_PLUGIN_KIND_H
#define DCP_WORKER_PLUGIN_MANAGER_PLUGIN_KIND_H

#include <optional>
#include <string_view>

namespace dcp {

/** @brief 插件运行类型 */
enum class PluginKind
{
    kHost,
    kModel,
};

inline constexpr std::string_view kHostPluginType = "host";
inline constexpr std::string_view kModelPluginType = "model";

/**
 * @brief 解析注册协议中的插件类型
 * @param pluginType 注册请求携带的类型字符串
 * @return 已识别类型；未知类型返回空
 */
inline std::optional<PluginKind> ParsePluginKind(std::string_view pluginType)
{
    if (pluginType == kHostPluginType) {
        return PluginKind::kHost;
    }
    if (pluginType == kModelPluginType) {
        return PluginKind::kModel;
    }
    return std::nullopt;
}

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_MANAGER_PLUGIN_KIND_H

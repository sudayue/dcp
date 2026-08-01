/**
 * @file PluginTypes.h
 * @brief Plugin Process 内类型定义
 */

#ifndef DCP_PLUGINS_CORE_PLUGIN_TYPES_H
#define DCP_PLUGINS_CORE_PLUGIN_TYPES_H

#include <cstdint>
#include <string>
#include <vector>

namespace dcp::plugin {

enum class PluginKind
{
    kModel,
    kHost,
};

struct PluginIdentity
{
    std::int64_t pluginId = 0;
    PluginKind kind = PluginKind::kModel;
    std::string name;
    std::string packageVersion;
};

struct PluginDescriptor
{
    PluginIdentity identity;
    std::string contractDigest;
    std::string modelInfoJson;
    std::vector<std::string> capabilities;
};

struct PluginExecuteResult
{
    bool success = false;
    std::string resultJson;
    std::string errorMessage;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_CORE_PLUGIN_TYPES_H

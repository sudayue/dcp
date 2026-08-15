/**
 * @file PluginTypes.h
 * @brief Plugin Process 内类型定义
 */

#ifndef DCP_PLUGINS_CORE_PLUGIN_TYPES_H
#define DCP_PLUGINS_CORE_PLUGIN_TYPES_H

#include <string>
#include <vector>

#include "common/Plugin/PluginIdentity.h"

namespace dcp::plugin {

using PluginKind = PluginType;
using PluginKey = dcp::PluginKey;
using PluginIdentity = dcp::PluginInfo;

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

/** @brief Plugin 同步计算的领域状态，不依赖 RPC 协议 */
enum class PluginCalculateStatus
{
    kSuccess,
    kInvalidArgument,
    kUnavailable,
    kFailed,
};

/** @brief Plugin 同步计算的协议无关结果 */
struct PluginCalculateResult
{
    PluginCalculateStatus status = PluginCalculateStatus::kFailed;
    std::string data;
    std::string message;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_CORE_PLUGIN_TYPES_H

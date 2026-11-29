#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_IDENTITY_CATALOG_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_IDENTITY_CATALOG_H

#include "PluginIdentityResolver.h"

namespace dcp::plugin {
/** @brief 在给定静态目录的只读快照中查询逻辑身份，目录缺失时返回数据库错误。 */
PluginIdentityResolveResult ResolvePluginIdentity(const std::filesystem::path& databasePath, std::string_view pluginId);

/** @brief 在给定静态目录中核对唯一 Model 身份，包版本不参与匹配。 */
PluginIdentityResolveResult ResolveModelIdentity(
    const std::filesystem::path& databasePath, const ModelIdentityMatch& match
);
}  // namespace dcp::plugin
#endif

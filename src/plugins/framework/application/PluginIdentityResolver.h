/**
 * @file PluginIdentityResolver.h
 * @brief 插件静态身份只读解析器
 */

#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_IDENTITY_RESOLVER_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_IDENTITY_RESOLVER_H

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "contracts/PluginContract.h"

namespace dcp::plugin {

enum class IdentityResolveStatus
{
    kFound,
    kNotFound,
    kDatabaseError,
    kInvalidArgument,
};

/** @brief 静态目录确认的实现及发布身份；不含实时实例或调度状态。 */
struct PluginReleaseIdentity
{
    std::string pluginId;
    std::string displayName;
    std::string adapter;
    std::string version;
};

struct PluginReleaseResolveResult
{
    IdentityResolveStatus status = IdentityResolveStatus::kDatabaseError;
    std::optional<PluginReleaseIdentity> release;
    std::string message;
};

/**
 * @brief 从 plugin.db 只读解析插件稳定身份
 *
 * 查询条件：plugin_id + version；Model 使用目录组合身份及包版本。
 * 不缓存运行状态，不写数据库。
 */
class PluginIdentityResolver
{
public:
    explicit PluginIdentityResolver(std::filesystem::path databasePath);

    /**
     * @brief 按逻辑身份和确切版本查询静态目录，只读且要求 schema 9。
     * @param pluginId 稳定插件标识。
     * @param version DCP 登记的确切实现版本。
     * @return 仅 kFound 携带有效发布身份；未登记和查询错误分别返回明确状态。
     */
    PluginReleaseResolveResult Resolve(std::string_view pluginId, std::string_view version) const;

private:
    std::filesystem::path m_databasePath;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_IDENTITY_RESOLVER_H

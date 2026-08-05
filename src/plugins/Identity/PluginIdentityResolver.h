/**
 * @file PluginIdentityResolver.h
 * @brief 插件静态身份只读解析器
 */

#ifndef DCP_PLUGINS_IDENTITY_PLUGIN_IDENTITY_RESOLVER_H
#define DCP_PLUGINS_IDENTITY_PLUGIN_IDENTITY_RESOLVER_H

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plugins/Core/PluginTypes.h"

namespace dcp::plugin {

enum class IdentityResolveStatus
{
    kFound,
    kDisabled,
    kNotFound,
    kDatabaseError,
};

struct IdentityResolveResult
{
    IdentityResolveStatus status = IdentityResolveStatus::kDatabaseError;
    std::optional<PluginIdentity> identity;
    std::string message;
};

struct IdentityVersionsResult
{
    IdentityResolveStatus status = IdentityResolveStatus::kDatabaseError;
    std::vector<std::string> versions;
    std::string message;
};

/**
 * @brief 从 plugin.db 只读解析插件稳定身份
 *
 * 查询条件：type + name + version → plugin_id / enabled。
 * 不缓存运行状态，不写数据库。
 */
class PluginIdentityResolver
{
public:
    explicit PluginIdentityResolver(std::filesystem::path databasePath);

    /**
     * @brief 解析插件身份
     * @param kind 插件类型（Model 或 Host）
     * @param name 插件名称
     * @param packageVersion 插件包版本
     * @return 包含状态、身份和错误信息的解析结果
     */
    IdentityResolveResult Resolve(PluginKind kind, std::string_view name,
                                  std::string_view packageVersion) const;

    /** @brief 查询同类型同名插件的已登记版本，用于身份差异诊断 */
    IdentityVersionsResult ListVersions(PluginKind kind, std::string_view name) const;

private:
    std::filesystem::path m_databasePath;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_IDENTITY_PLUGIN_IDENTITY_RESOLVER_H

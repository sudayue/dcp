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

#include "common/Plugin/PluginDescriptor.h"

namespace dcp::plugin {

enum class IdentityResolveStatus
{
    kFound,
    kDisabled,
    kNotFound,
    kDatabaseError,
    kInvalidArgument,
    kDigestUnbound,
    kDigestMismatch,
};

/** @brief 静态目录确认的实现及发布身份；不含实时实例或调度状态。 */
struct PluginReleaseIdentity
{
    std::string pluginId;
    std::string displayName;
    PluginSource source;
    std::string adapter;
    std::string version;
    std::string packageDigest;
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
 * 查询条件：plugin_id + version + package_digest；Model 使用原名称和版本映射。
 * 不缓存运行状态，不写数据库。
 */
class PluginIdentityResolver
{
public:
    explicit PluginIdentityResolver(std::filesystem::path databasePath);

    /**
     * @brief 按逻辑身份和确切版本验证实际包摘要，静态目录只读且要求 schema 6。
     * @param pluginId 稳定插件标识。
     * @param version DCP 登记的确切实现版本。
     * @param packageDigest 当前实际实现的 SHA-256 摘要。
     * @return 仅 kFound 携带有效发布身份；停用、未绑定、摘要冲突分别返回明确状态。
     */
    PluginReleaseResolveResult Resolve(std::string_view pluginId, std::string_view version,
                                       std::string_view packageDigest) const;

    /**
     * @brief 通过外部 Model 原名称和版本映射为 DCP 发布身份，再验证实际包摘要。
     * @note 不改写外部名称，不猜测数字标识；多条匹配视为登记冲突。
     */
    PluginReleaseResolveResult ResolveModel(std::string_view externalName, std::string_view externalVersion,
                                            std::string_view packageDigest) const;

private:
    std::filesystem::path m_databasePath;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_IDENTITY_PLUGIN_IDENTITY_RESOLVER_H

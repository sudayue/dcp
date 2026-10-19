/**
 * @file PluginIdentityResolver.h
 * @brief 插件静态身份只读查询
 */

#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_IDENTITY_RESOLVER_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_IDENTITY_RESOLVER_H

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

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
    std::string displayName;  ///< 可选运维元数据，原值保留；缺失为空字符串。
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
 * @brief 按逻辑身份和确切版本只读查询 Schema 10 的 plugin.db。
 * @param databasePath 本次调用借用的静态目录路径；缺失时不创建数据库。
 * @param pluginId 稳定插件标识；Model 使用目录组合身份。
 * @param version DCP 登记的确切实现版本；Model 使用包版本。
 * @return 仅 kFound 携带有效发布身份；身份缺失、超长或版本非法返回 kInvalidArgument，未登记返回 kNotFound，
 *         打开、Schema 或目录数据错误返回 kDatabaseError。
 * @note 查询边界与版本先于数据库访问校验，身份按原值精确匹配；每次调用独立打开并释放只读连接，不缓存运行状态。
 *       不创建或迁移数据库，不消费外部包名称/版本映射；完整静态目录审计由导入及迁移工具维护。
 */
PluginReleaseResolveResult ResolvePluginRelease(
    const std::filesystem::path& databasePath, std::string_view pluginId, std::string_view version
);

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_IDENTITY_RESOLVER_H

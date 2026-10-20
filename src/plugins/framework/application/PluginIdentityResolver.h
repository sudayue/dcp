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
    kAmbiguous,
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
    std::string functionType;  ///< Model 的规范类型；其它 adapter 为空。
    std::string modelId;       ///< Model 的权威目录 ID；其它 adapter 为空。
};

/** @brief 外部 Model 包提供的匹配事实；类型和版本已按包规则规范化。 */
struct ModelReleaseMatch
{
    std::string functionType;
    std::string externalName;
    std::string externalVersion;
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

/**
 * @brief 按规范类型、外部名称和外部版本匹配 Schema 10 中唯一的 Model 发布。
 * @param databasePath 静态身份目录路径，缺失时不创建数据库。
 * @param match 包元数据提供的精确匹配字段，不接受人工指定的 plugin_id。
 * @return 唯一匹配为 kFound，未匹配为 kNotFound，多条匹配为 kAmbiguous；非法输入及目录错误独立返回。
 * @note 返回目录的 plugin_id、model_id 与 DCP 发布版本；包内可选 id 由加载入口核对，不参与选择。
 */
PluginReleaseResolveResult ResolveModelRelease(
    const std::filesystem::path& databasePath, const ModelReleaseMatch& match
);

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_IDENTITY_RESOLVER_H

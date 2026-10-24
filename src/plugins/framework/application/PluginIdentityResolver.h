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

/// 正式插件进程的只读静态身份库，相对安装根工作目录；不随 RPC 版本变化。
inline constexpr const char* kPluginDatabasePath = "data/db/plugin.db";

enum class IdentityResolveStatus
{
    kFound,
    kNotFound,
    kAmbiguous,
    kDatabaseError,
    kInvalidArgument,
};

/** @brief 静态目录确认的实现身份；不含发布版本、实时实例或调度状态。 */
struct PluginIdentity
{
    std::string pluginId;
    std::string displayName;  ///< 可选运维元数据，原值保留；缺失为空字符串。
    std::string adapter;
    std::string functionType;  ///< Model 的规范类型；其它 adapter 为空。
    std::string modelId;       ///< Model 的权威目录 ID；其它 adapter 为空。
};

/** @brief 外部 Model 包提供的稳定身份事实；类型已按包规则规范化。 */
struct ModelIdentityMatch
{
    std::string functionType;
    std::string externalName;
};

struct PluginIdentityResolveResult
{
    IdentityResolveStatus status = IdentityResolveStatus::kDatabaseError;
    std::optional<PluginIdentity> identity;
    std::string message;
};

/**
 * @brief 按逻辑身份只读查询 Schema 12 的 plugin.db。
 * @param databasePath 本次调用借用的静态目录路径；缺失时不创建数据库。
 * @param pluginId 稳定插件标识；Model 使用目录组合身份。
 * @return 仅 kFound 携带有效身份；身份缺失或超长返回 kInvalidArgument，未登记返回 kNotFound，
 *         打开、Schema 或目录数据错误返回 kDatabaseError。
 * @note 每次调用独立打开只读快照并释放连接，不创建、迁移数据库或管理运行状态；发布版本由实际插件提供。
 */
PluginIdentityResolveResult ResolvePluginIdentity(const std::filesystem::path& databasePath, std::string_view pluginId);

/**
 * @brief 按规范类型和外部名称确认唯一 Model 身份。
 * @param databasePath Schema 12 静态目录路径，缺失时不创建数据库。
 * @param match 包元数据提供的精确匹配字段，不包含模型版本或人工指定的 plugin_id。
 * @return 唯一身份为 kFound，缺身份为 kNotFound，多个身份为 kAmbiguous；非法输入及目录错误独立返回。
 * @note 包版本不参与身份查询；包内可选 id 由加载入口核对，不用于消除歧义。
 */
PluginIdentityResolveResult ResolveModelIdentity(
    const std::filesystem::path& databasePath, const ModelIdentityMatch& match
);

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_IDENTITY_RESOLVER_H

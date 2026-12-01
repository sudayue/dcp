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

/** @brief 静态目录确认的实现身份；不含发布版本、实时实例或调度状态。 */
struct CatalogPluginIdentity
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
    std::optional<CatalogPluginIdentity> identity;
    std::string message;
};

/** @brief 返回 SDK 读取的静态目录，供运维声明描述缓存的依赖文件。 */
const std::filesystem::path& DefaultPluginIdentityPath();

/** @brief 在 SDK 静态目录中按逻辑身份只读查询，仅 kFound 携带身份。 */
PluginIdentityResolveResult ResolvePluginIdentity(std::string_view pluginId);

/** @brief 在 SDK 静态目录中按规范类型和外部名称确认唯一 Model 身份。 */
PluginIdentityResolveResult ResolveModelIdentity(const ModelIdentityMatch& match);
}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_IDENTITY_RESOLVER_H

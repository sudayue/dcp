/**
 * @file HostRegistry.h
 * @brief Host Plugin 权威身份只读解析接口
 */

#ifndef DCP_PLUGINS_HOST_REGISTRY_HOST_REGISTRY_H
#define DCP_PLUGINS_HOST_REGISTRY_HOST_REGISTRY_H

#include <cstdint>
#include <optional>
#include <string>

#include "HostIdentity.h"

namespace dcp {

enum class HostResolutionStatus
{
    kResolved,
    kDatabaseUnavailable,
    kSchemaIncompatible,
    kQueryFailed,
    kNotRegistered,
    kDisabled,
    kInvalidPluginId
};

struct HostResolutionResult
{
    HostResolutionStatus status = HostResolutionStatus::kQueryFailed;
    std::optional<HostIdentity> identity;
    std::string message;

    /** @brief 判断是否成功解析到合法正数身份 */
    bool IsResolved() const;
};

class HostRegistry
{
public:
    /** @brief 创建只读 Host 身份解析器 */
    explicit HostRegistry(std::string databasePath);

    /**
     * @brief 按 Host 包名和版本解析权威 plugin_id
     * @param name plugin.yaml 中的稳定包名
     * @param version Plugin 版本
     * @return 结构化解析结果
     */
    HostResolutionResult Resolve(const std::string& name, const std::string& version) const;

private:
    std::string m_databasePath;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_HOST_REGISTRY_HOST_REGISTRY_H

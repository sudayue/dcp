/**
 * @file ModelRegistry.h
 * @brief 模型身份只读解析接口
 */

#ifndef DCP_PLUGINS_MODEL_HOST_REGISTRY_MODEL_REGISTRY_H
#define DCP_PLUGINS_MODEL_HOST_REGISTRY_MODEL_REGISTRY_H

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "plugins/ModelHost/ModelPackageInfo.h"

namespace dcp {

/**
 * @struct ModelIdentity
 * @brief 权威插件数据库解析出的模型身份
 */
struct ModelIdentity
{
    std::int64_t pluginId = 0;
};

/**
 * @struct ModelFieldDifference
 * @brief 模型包身份字段与数据库基线的差异
 */
struct ModelFieldDifference
{
    std::string fieldName;
    std::string actualValue;
    std::string baselineValue;
};

/**
 * @enum ModelResolutionStatus
 * @brief 模型身份解析结果分类
 */
enum class ModelResolutionStatus
{
    kResolved,
    kDatabaseUnavailable,
    kSchemaIncompatible,
    kQueryFailed,
    kNotRegistered,
    kDisabled,
    kFieldMismatch,
    kInvalidPluginId
};

/**
 * @struct ModelResolutionResult
 * @brief 一次身份解析的完整结果
 */
struct ModelResolutionResult
{
    ModelResolutionStatus status = ModelResolutionStatus::kQueryFailed;
    std::optional<ModelIdentity> identity;
    std::vector<ModelFieldDifference> differences;
    std::string message;

    /**
     * @brief 判断是否成功解析到合法身份
     * @return 仅 status 为 kResolved 且 identity 存在时返回 true
     */
    bool IsResolved() const;
};

class ModelRegistry
{
public:
    /**
     * @brief 创建只读模型身份解析器
     * @param databasePath plugin.db 路径
     */
    explicit ModelRegistry(std::string databasePath);

    /**
     * @brief 规范化身份字段并从 plugin.db 解析唯一正数 plugin_id
     * @param packageInfo 模型包中的原始身份字段
     * @return 包含状态、身份、字段差异和错误信息的解析结果
     */
    ModelResolutionResult Resolve(const ModelPackageInfo& packageInfo) const;

private:
    std::string m_databasePath;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_HOST_REGISTRY_MODEL_REGISTRY_H

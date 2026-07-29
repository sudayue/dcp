/**
 * @file ModelIndex.h
 * @brief Master 模型索引应用接口
 */

#ifndef DCP_MASTER_APPLICATION_MODEL_MODEL_INDEX_H
#define DCP_MASTER_APPLICATION_MODEL_MODEL_INDEX_H

#include <cstdint>
#include <string>
#include <vector>

namespace dcp {

/** @brief plugin_id 查询状态 */
enum class ModelLookupStatus
{
    kResolved,
    kNotFound,
    kConflict,
};

/** @brief 当前有效模型的只读描述 */
struct ModelDescriptor
{
    std::int64_t pluginId = -1;
    std::string routeKey;
    std::string modelInfoJson;
};

/** @brief plugin_id 解析结果 */
struct ModelLookupResult
{
    ModelLookupStatus status = ModelLookupStatus::kNotFound;
    std::string routeKey;
};

/**
 * @class ModelIndex
 * @brief ModelHost 模型的只读运行时索引
 */
class ModelIndex
{
public:
    virtual ~ModelIndex() = default;

    /**
     * @brief 将 plugin_id 解析为 route_key
     * @param pluginId ModelHost 上报的 plugin_id
     * @return 当前有效模型的解析状态和 route_key
     */
    virtual ModelLookupResult ResolveModel(std::int64_t pluginId) const = 0;

    /**
     * @brief 列出当前有效模型
     * @return 按 plugin_id 排序的模型描述
     */
    virtual std::vector<ModelDescriptor> ListModels() const = 0;
};

}  // namespace dcp

#endif  // DCP_MASTER_APPLICATION_MODEL_MODEL_INDEX_H

/**
 * @file ModelIndex.h
 * @brief Master 模型索引应用接口
 */

#ifndef DCP_MASTER_APPLICATION_MODEL_MODEL_INDEX_H
#define DCP_MASTER_APPLICATION_MODEL_MODEL_INDEX_H

#include <string>
#include <vector>

namespace dcp {

/** @brief Model ID 查询状态 */
enum class ModelLookupStatus
{
    kResolved,
    kNotFound,
    kConflict,
};

/** @brief 当前有效模型的只读描述 */
struct ModelDescriptor
{
    int modelId = -1;
    std::string pluginId;
    std::string modelInfoJson;
};

/** @brief Model ID 解析结果 */
struct ModelLookupResult
{
    ModelLookupStatus status = ModelLookupStatus::kNotFound;
    std::string pluginId;
};

/**
 * @class ModelIndex
 * @brief ModelManager 模型的只读运行时索引
 */
class ModelIndex
{
public:
    virtual ~ModelIndex() = default;

    /**
     * @brief 将 Model ID 解析为最终 Plugin ID
     * @param modelId ModelManager 上报的模型标识
     * @return 当前有效模型的解析状态和 Plugin ID
     */
    virtual ModelLookupResult ResolveModel(int modelId) const = 0;

    /**
     * @brief 列出当前有效模型
     * @return 按 Model ID 排序的模型描述
     */
    virtual std::vector<ModelDescriptor> ListModels() const = 0;
};

}  // namespace dcp

#endif  // DCP_MASTER_APPLICATION_MODEL_MODEL_INDEX_H

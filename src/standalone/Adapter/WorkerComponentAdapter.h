/**
 * @file WorkerComponentAdapter.h
 * @brief Standalone WorkerComponent 到 Master 应用接口的适配器
 */

#ifndef DCP_STANDALONE_ADAPTER_WORKER_COMPONENT_ADAPTER_H
#define DCP_STANDALONE_ADAPTER_WORKER_COMPONENT_ADAPTER_H

#include <memory>
#include <vector>

#include "Application/Execution/ExecutionPort.h"
#include "Application/Model/ModelIndex.h"
#include "Application/Plugin/PluginAvailabilityView.h"

namespace dcp {

class WorkerComponent;

/**
 * @class WorkerComponentAdapter
 * @brief 将本地 Worker 能力适配为 Master 应用接口
 */
class WorkerComponentAdapter final : public ExecutionPort, public PluginAvailabilityView, public ModelIndex
{
public:
    /**
     * @brief 构造本地 Worker 应用接口适配器
     * @param workerComponent 被适配的 Worker 组件
     */
    explicit WorkerComponentAdapter(std::shared_ptr<WorkerComponent> workerComponent);

    /**
     * @brief 通过本地 Worker 执行 plugin_id 作业
     * @param request 执行请求
     * @param response 执行响应输出
     * @return Worker 是否完成调用
     */
    bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response) override;
    /**
     * @brief 聚合本地活动插件提供的算法
     * @return 去重并排序后的算法可用性
     */
    std::vector<AlgorithmAvailability> ListAlgorithms() const override;
    /**
     * @brief 从本地实时注册表解析 ModelManager 的 Model ID
     * @param modelId 待解析的模型标识
     * @return 模型解析结果
     */
    ModelLookupResult ResolveModel(int modelId) const override;
    /**
     * @brief 列出本地实时注册表中的 ModelManager 模型
     * @return 当前活动模型描述
     */
    std::vector<ModelDescriptor> ListModels() const override;

private:
    std::shared_ptr<WorkerComponent> m_workerComponent;
};

}  // namespace dcp

#endif  // DCP_STANDALONE_ADAPTER_WORKER_COMPONENT_ADAPTER_H

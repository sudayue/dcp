/**
 * @file WorkerComponentExecutor.h
 * @brief 基于 WorkerComponent 的 JobExecutor 实现
 *
 * 将 Master 的 JobExecutor 接口委托给 WorkerComponent，
 * 使 Master 调度请求通过 Worker 路由到远程插件容器。
 *
 * @see JobExecutor
 * @see WorkerComponent
 * @see LocalJobExecutor
 */

#ifndef DCP_STANDALONE_WORKER_COMPONENT_EXECUTOR_H
#define DCP_STANDALONE_WORKER_COMPONENT_EXECUTOR_H

#include "executor/JobExecutor.h"

namespace dcp {

class WorkerComponent;

/**
 * @class WorkerComponentExecutor
 * @brief 委托给 WorkerComponent 的作业执行器
 *
 * HasAlgorithm 始终返回 true（透传，由 Worker 端校验）。
 * ListAlgorithms 返回空（由 WorkerComponent 查询）。
 */
class WorkerComponentExecutor : public JobExecutor {
public:
    explicit WorkerComponentExecutor(WorkerComponent* worker);
    ~WorkerComponentExecutor() override = default;

    bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response) override;

    bool HasAlgorithm(const std::string& algorithm) const override;

    std::vector<std::string> ListAlgorithms() const override;

    std::vector<PluginMeta> ListModelMetas() const override;

private:
    WorkerComponent* m_worker;  // 非拥有
};

}  // namespace dcp

#endif  // DCP_STANDALONE_WORKER_COMPONENT_EXECUTOR_H

/**
 * @file TaskExecutor.h
 * @brief Worker Task 业务执行入口
 */

#ifndef DCP_WORKER_TASK_TASK_EXECUTOR_H
#define DCP_WORKER_TASK_TASK_EXECUTOR_H

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "Plugin/PluginManager.h"
#include "TaskCapacity.h"
#include "TaskCoordinator.h"
#include "worker_execution.pb.h"

namespace dcp {

struct TaskExecutorOptions
{
    std::size_t maxTasks = 4;                ///< Worker 共享 Task 容量
    TaskCoordinatorOptions taskCoordinator;  ///< 异步 Task 协调策略
};

/**
 * @class TaskExecutor
 * @brief 组合 TaskCapacity、TaskCoordinator 与 PluginManager 调用边界
 *
 * 本类借用 PluginManager，不拥有 Plugin 生命周期，也不接触 Channel 或实时路由实现。
 */
class TaskExecutor
{
public:
    /**
     * @brief 创建 Task 执行入口
     * @param pluginManager 必须比本对象长寿的 Plugin 管理入口
     * @param options Task 容量与协调策略
     */
    explicit TaskExecutor(PluginManager& pluginManager, TaskExecutorOptions options = {});
    /** @brief 停止 Task 后台协调并解除 Plugin 失效回调 */
    ~TaskExecutor();

    /** @brief 禁止复制 Task 执行入口 */
    TaskExecutor(const TaskExecutor&) = delete;
    /** @brief 禁止复制赋值 Task 执行入口 */
    TaskExecutor& operator=(const TaskExecutor&) = delete;

    /** @brief 启动异步 Task 状态协调 */
    bool Start();
    /** @brief 停止接收新 Task、停止协调并释放全部 Task 绑定 */
    void Stop();

    /** @brief 创建绑定到固定 Plugin 实例的异步 Task */
    WorkerExecutionFailureReason StartTask(const dcp::v1::StartTaskRequest& request,
                                           dcp::v1::StartTaskResponse* response);
    /** @brief 查询 Worker 保存的异步 Task 状态 */
    WorkerExecutionFailureReason GetTask(const dcp::v1::GetTaskRequest& request, dcp::v1::GetTaskResponse* response);
    /** @brief 在共享容量内同步调用指定 route_key */
    WorkerExecutionFailureReason CalculateTask(const dcp::v1::CalculateTaskRequest& request,
                                               dcp::v1::CalculateTaskResponse* response);

    /** @brief 返回当前共享执行数 */
    std::size_t ActiveTaskCount() const;
    /** @brief 返回共享执行容量上限 */
    std::size_t MaxTaskCount() const;
    /** @brief 捕获共享负载与来源代次 */
    LoadSnapshot CaptureLoadSnapshot() const;
    /** @brief 设置锁外 Task 事件回调 */
    void SetTaskEventCallback(TaskCoordinator::EventCallback callback);
    /** @brief 设置锁外负载变化回调 */
    void SetTaskLoadChangedCallback(std::function<void()> callback);

private:
    /** @brief 将 Plugin 实例移除映射为 Task 绑定失败 */
    void HandlePluginRemoved(const PluginRemovedEvent& event);
    /** @brief 为 route_key 选择并固定一个 Plugin 实例 */
    std::optional<PluginExecutionTarget> SelectExecutionTarget(const std::string& routeKey);
    /** @brief 向固定实例分发异步执行启动 */
    ExecutionStartDispatchResult DispatchStartExecution(const PluginExecutionTarget& target, const std::string& jobId,
                                                        const std::string& payloadJson);
    /** @brief 向固定实例查询异步执行状态 */
    ExecutionQueryResult DispatchGetExecution(const PluginExecutionTarget& target, const std::string& jobId);
    /** @brief 将 Task 绑定目标转换为 Plugin 精确路由 */
    static PluginRoute ToPluginRoute(const PluginExecutionTarget& target);

    PluginManager& m_pluginManager;
    TaskCapacity m_taskCapacity;
    std::unique_ptr<TaskCoordinator> m_taskCoordinator;
};

}  // namespace dcp

#endif  // DCP_WORKER_TASK_TASK_EXECUTOR_H

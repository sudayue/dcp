/**
 * @file TaskService.h
 * @brief Worker 统一 Task 业务服务
 *
 * 组合原 TaskCapacity（共享容量）、TaskCoordinator（异步绑定与轮询）与
 * TaskExecutor（Plugin 调用边界）为单一内聚服务。
 * 本头文件 proto-free，不依赖任何 protobuf 生成代码。
 */

#ifndef DCP_WORKER_TASK_TASK_SERVICE_H
#define DCP_WORKER_TASK_TASK_SERVICE_H

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

#include "Plugin/PluginService.h"
#include "TaskTypes.h"

namespace dcp {

/**
 * @struct TaskServiceCallbacks
 * @brief TaskService 构造期固定的事件与负载通知回调
 *
 * 回调在构造时注入且之后不可替换；所有调用均在锁外执行并做异常隔离。
 */
struct TaskServiceCallbacks
{
    std::function<void(const WorkerTaskEvent&)> taskEvent;  ///< Task 状态事件（锁外调用）
    std::function<void()> taskLoadChanged;                  ///< 共享负载变化（锁外调用）
};

/**
 * @class TaskService
 * @brief Worker 统一 Task 业务服务
 *
 * 同步（Calculate）与异步（StartTask）共享同一 maxTasks 容量（RAII Permit）。
 * 异步任务通过后台 bthread 轮询 Plugin 实例状态，终态后发布事件并释放容量。
 * 本类借用 PluginService，不拥有 Plugin 生命周期。
 */
class TaskService
{
public:
    /**
     * @brief 创建统一 Task 业务服务
     * @param options 容量、轮询与保留策略
     * @param plugins 必须比本对象长寿的 Plugin 业务入口
     * @param callbacks 构造期固定的事件/负载通知回调，之后不可替换
     */
    TaskService(TaskServiceOptions options, PluginService& plugins, TaskServiceCallbacks callbacks = {});
    /** @brief 停止后台协调并释放全部绑定 */
    ~TaskService();

    /** @brief 禁止复制 */
    TaskService(const TaskService&) = delete;
    /** @brief 禁止复制赋值 */
    TaskService& operator=(const TaskService&) = delete;

    /** @brief 启动异步 Task 状态监控 */
    bool Start();
    /** @brief 停止接收新 Task、停止协调并释放全部 Task 绑定 */
    void Stop();

    /** @brief 在共享容量内同步调用指定 route_key */
    TaskCalculateResult Calculate(const TaskCalculateCommand& command);
    /** @brief 创建绑定到固定 Plugin 实例的异步 Task */
    TaskStartResult StartTask(const TaskStartCommand& command);
    /** @brief 查询 Worker 保存的异步 Task 状态 */
    TaskQueryResult GetTask(const TaskQuery& query);
    /** @brief 返回服务生命周期状态 */
    TaskServiceState GetState() const;

    // ----- 负载上报 -----

    /** @brief 捕获共享负载与来源代次 */
    LoadSnapshot CaptureLoadSnapshot() const;
    /** @brief 返回当前共享执行数 */
    std::size_t ActiveTaskCount() const;
    /** @brief 返回共享执行容量上限 */
    std::size_t MaxTaskCount() const;

    // ----- Plugin 移除联动 -----

    /**
     * @brief 处理 Plugin 实例移除：将绑定到该实例的未终态任务置为失败
     *
     * 由上层（WorkerApp/StandaloneApp）经 PluginService 构造期固定的
     * removedCallback 调用；对已停止服务为安全空操作。
     */
    void OnPluginRemoved(const worker::PluginRemoved& removed);

    // ----- 测试辅助 -----

    /** @brief 执行一次状态查询轮询，供确定性测试共用 */
    void PollOnce();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_WORKER_TASK_TASK_SERVICE_H

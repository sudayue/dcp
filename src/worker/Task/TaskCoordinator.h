/**
 * @file TaskCoordinator.h
 * @brief Worker 异步任务绑定与状态协调器
 */

#ifndef DCP_WORKER_TASK_TASK_COORDINATOR_H
#define DCP_WORKER_TASK_TASK_COORDINATOR_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "plugin_runtime.pb.h"
#include "worker_execution.pb.h"

namespace dcp {

struct PluginExecutionTarget
{
    std::string routeKey;
    std::string pluginId;
    std::string instanceId;
    std::string rpcEndpoint;
};

enum class ExecutionStartDispatchStatus
{
    kAccepted,
    kRejected,
    kUncertain,
};

struct ExecutionStartDispatchResult
{
    ExecutionStartDispatchStatus status = ExecutionStartDispatchStatus::kRejected;
    std::string message;
};

enum class ExecutionQueryStatus
{
    kFound,
    kNotFound,
    kUnavailable,
};

struct ExecutionQueryResult
{
    ExecutionQueryStatus status = ExecutionQueryStatus::kUnavailable;
    dcp::plugin::v1::ExecutionState state = dcp::plugin::v1::EXECUTION_STATE_UNSPECIFIED;
    std::uint32_t progressPercent = 0;
    google::protobuf::Struct result;
    std::string errorMessage;
};

struct TaskBinding
{
    std::string jobId;
    std::string routeKey;
    std::string pluginId;
    std::string instanceId;
    std::string rpcEndpoint;
    std::string payloadJson;
    dcp::v1::JobState state = dcp::v1::JOB_STATE_PENDING;
    std::uint32_t progressPercent = 0;
    google::protobuf::Struct result;
    std::string errorMessage;
    std::uint64_t nextEventRevision = 1;
    std::uint32_t consecutiveQueryFailures = 0;
};

struct WorkerTaskEvent
{
    std::string jobId;
    dcp::v1::JobState state = dcp::v1::JOB_STATE_UNSPECIFIED;
    std::uint32_t progressPercent = 0;
    google::protobuf::Struct result;
    std::string errorMessage;
    std::uint64_t eventRevision = 0;
};

struct TaskCoordinatorOptions
{
    std::size_t maxTasks = 4;
    std::chrono::milliseconds pollInterval{200};
    std::uint32_t queryFailureThreshold = 2;
};

class TaskCoordinator
{
public:
    using SelectTargetFunction = std::function<std::optional<PluginExecutionTarget>(const std::string&)>;
    using StartExecutionFunction = std::function<ExecutionStartDispatchResult(const PluginExecutionTarget&,
                                                                              const std::string&, const std::string&)>;
    using QueryExecutionFunction =
        std::function<ExecutionQueryResult(const PluginExecutionTarget&, const std::string&)>;
    using EventCallback = std::function<void(const WorkerTaskEvent&)>;
    using LoadChangedCallback = std::function<void()>;
    using InstanceUnhealthyCallback = std::function<void(const PluginExecutionTarget&)>;

    /** @brief 构造任务协调器并注入插件选择、启动和查询边界 */
    TaskCoordinator(TaskCoordinatorOptions options, SelectTargetFunction selectTarget,
                    StartExecutionFunction startExecution, QueryExecutionFunction queryExecution);
    /** @brief 停止监控并释放任务协调器 */
    ~TaskCoordinator();

    TaskCoordinator(const TaskCoordinator&) = delete;
    TaskCoordinator& operator=(const TaskCoordinator&) = delete;

    /** @brief 启动异步 Execution 状态监控 */
    void Start();
    /** @brief 停止异步 Execution 状态监控 */
    void Stop();
    /** @brief 幂等创建绑定到固定插件实例的任务 */
    void StartTask(const dcp::v1::StartTaskRequest& request, dcp::v1::StartTaskResponse* response);
    /** @brief 查询 Worker 保存的任务状态 */
    void GetTask(const dcp::v1::GetTaskRequest& request, dcp::v1::GetTaskResponse* response) const;
    /** @brief 将绑定指定插件实例的未完成任务标记失败 */
    void FailBindingsForInstance(const std::string& instanceId, const std::string& errorMessage);

    /** @brief 查询指定 Job 的插件实例绑定 */
    std::optional<TaskBinding> FindBinding(const std::string& jobId) const;
    /** @brief 返回当前非终态任务数 */
    std::size_t ActiveTaskCount() const;
    /** @brief 返回允许的最大并发任务数 */
    std::size_t MaxTaskCount() const;

    /** @brief 设置向 Master 上报状态事件的回调 */
    void SetEventCallback(EventCallback callback);
    /** @brief 设置任务负载变化回调 */
    void SetLoadChangedCallback(LoadChangedCallback callback);
    /** @brief 设置插件实例连续查询失败回调 */
    void SetInstanceUnhealthyCallback(InstanceUnhealthyCallback callback);

private:
    struct BindingUpdate
    {
        std::optional<WorkerTaskEvent> event;
        bool becameTerminal = false;
    };

    static bool IsTerminal(dcp::v1::JobState state);
    static dcp::v1::JobState MapExecutionState(dcp::plugin::v1::ExecutionState state);
    static void WriteStatus(dcp::v1::OperationCode code, const std::string& message, dcp::v1::OperationStatus* status);
    static void* MonitorRoutine(void* argument);
    void MonitorOnce();
    BindingUpdate ApplyQueryResult(const std::string& jobId, const ExecutionQueryResult& queryResult);
    BindingUpdate FailTask(const std::string& jobId, const std::string& errorMessage);
    void PublishUpdate(BindingUpdate update);

    TaskCoordinatorOptions m_options;
    SelectTargetFunction m_selectTarget;
    StartExecutionFunction m_startExecution;
    QueryExecutionFunction m_queryExecution;

    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, TaskBinding> m_bindings;
    std::size_t m_activeTasks = 0;
    EventCallback m_eventCallback;
    LoadChangedCallback m_loadChangedCallback;
    InstanceUnhealthyCallback m_instanceUnhealthyCallback;

    std::atomic<bool> m_running{false};
    bool m_monitorStarted = false;
    bthread_t m_monitorBthread{};
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;
};

}  // namespace dcp

#endif  // DCP_WORKER_TASK_TASK_COORDINATOR_H

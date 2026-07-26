/**
 * @file TaskCoordinator.h
 * @brief Worker 异步任务绑定与状态协调器
 */

#ifndef DCP_WORKER_TASK_TASK_COORDINATOR_H
#define DCP_WORKER_TASK_TASK_COORDINATOR_H

#include <atomic>
#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "ExecutionCapacity.h"
#include "plugin_runtime.pb.h"
#include "worker_execution.pb.h"

namespace dcp {

struct PluginExecutionTarget
{
    std::string routeKey;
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

/**
 * @brief Worker 执行入口返回给协议 Adapter 的类型化失败原因
 */
enum class WorkerExecutionFailureReason
{
    kNone,
    kCapacityExhausted,
    kRejected,
    kInternal,
};

/**
 * @brief Worker 内部任务绑定所处的调度阶段
 */
enum class TaskBindingPhase
{
    kDispatching,
    kQuerying,
    kTerminal,
};

struct TaskBindingSnapshot
{
    std::string jobId;
    std::string routeKey;
    std::string instanceId;
    std::string rpcEndpoint;
    TaskBindingPhase phase = TaskBindingPhase::kDispatching;
    dcp::v1::JobState state = dcp::v1::JOB_STATE_PENDING;
    std::uint32_t progressPercent = 0;
    google::protobuf::Struct result;
    std::string errorMessage;
    std::uint64_t nextEventRevision = 1;
    std::uint32_t consecutiveQueryFailures = 0;
    dcp::v1::OperationCode startStatusCode = dcp::v1::OPERATION_CODE_UNAVAILABLE;
    std::string startStatusMessage = "任务正在分发";
    WorkerExecutionFailureReason startFailureReason = WorkerExecutionFailureReason::kRejected;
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
    std::chrono::milliseconds pollInterval{200};          ///< 后台轮询间隔
    std::size_t maxConcurrentPolls = 4;                   ///< 固定状态查询并发窗口
    std::size_t maxPollsPerCycle = 256;                   ///< 单轮最大查询任务数
    std::uint32_t queryFailureThreshold = 2;              ///< 连续查询失败阈值
    std::chrono::milliseconds terminalRetention{600000};  ///< 终态任务保留时间
    std::size_t maxTerminalTasks = 1000;                  ///< 终态任务数量上限
    std::size_t maxResultBytesPerTask = 1024 * 1024;      ///< 单任务结果字节上限
    std::size_t maxTotalResultBytes = 16 * 1024 * 1024;   ///< 全部保留结果字节预算
    std::size_t cleanupBatchSize = 64;                    ///< 单次最多清理的终态任务数
    std::function<std::chrono::steady_clock::time_point()> clockNow = []() { return std::chrono::steady_clock::now(); };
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
    using InstanceUnhealthyCallback = std::function<void(const PluginExecutionTarget&)>;

    /** @brief 构造任务协调器并注入插件选择、启动和查询边界 */
    TaskCoordinator(TaskCoordinatorOptions options, ExecutionCapacity& capacity, SelectTargetFunction selectTarget,
                    StartExecutionFunction startExecution, QueryExecutionFunction queryExecution);
    /** @brief 停止监控并释放任务协调器 */
    ~TaskCoordinator();

    TaskCoordinator(const TaskCoordinator&) = delete;
    TaskCoordinator& operator=(const TaskCoordinator&) = delete;

    /** @brief 启动异步 Execution 状态监控 */
    bool Start();
    /** @brief 停止异步 Execution 状态监控 */
    void Stop();
    /**
     * @brief 幂等创建绑定到固定插件实例的任务
     * @return 供协议 Adapter 映射的类型化失败原因
     */
    WorkerExecutionFailureReason StartTask(const dcp::v1::StartTaskRequest& request,
                                           dcp::v1::StartTaskResponse* response);
    /** @brief 查询 Worker 保存的任务状态 */
    void GetTask(const dcp::v1::GetTaskRequest& request, dcp::v1::GetTaskResponse* response);
    /** @brief 将绑定指定插件实例的未完成任务标记失败 */
    void FailBindingsForInstance(const std::string& instanceId, const std::string& errorMessage);

    /** @brief 执行一次状态查询轮询，供后台循环与确定性测试共用 */
    void PollOnce();

    /** @brief 查询指定 Job 的插件实例绑定 */
    std::optional<TaskBindingSnapshot> FindBinding(const std::string& jobId) const;

    /** @brief 设置向 Master 上报状态事件的回调 */
    void SetEventCallback(EventCallback callback);
    /** @brief 设置插件实例连续查询失败回调 */
    void SetInstanceUnhealthyCallback(InstanceUnhealthyCallback callback);

private:
    struct PollTarget
    {
        std::string jobId;
        PluginExecutionTarget target;
    };

    struct PollContext
    {
        TaskCoordinator* coordinator = nullptr;
        PollTarget pollTarget;
    };

    struct BindingUpdate
    {
        std::optional<WorkerTaskEvent> event;
        bool invalidResult = false;
        std::optional<ExecutionPermit> releasedPermit;
    };

    struct RequestFingerprint
    {
        std::array<std::uint64_t, 2> values{};
        std::size_t payloadBytes = 0;

        bool operator==(const RequestFingerprint& other) const
        {
            return values == other.values && payloadBytes == other.payloadBytes;
        }
    };

    struct OwnedTaskBinding
    {
        TaskBindingSnapshot snapshot;
        RequestFingerprint requestFingerprint;
        ExecutionPermit permit;
        std::chrono::steady_clock::time_point terminalAt;
        std::size_t resultBytes = 0;
    };

    static bool IsTerminal(dcp::v1::JobState state);
    static RequestFingerprint FingerprintRequest(const std::string& routeKey, const std::string& payloadJson);
    static dcp::v1::JobState MapExecutionState(dcp::plugin::v1::ExecutionState state);
    static void WriteStatus(dcp::v1::OperationCode code, const std::string& message, dcp::v1::OperationStatus* status);
    static void* MonitorRoutine(void* argument);
    static void* PollBindingRoutine(void* argument);
    void PollOnceImpl(bool stopAware);
    void PollBinding(const PollTarget& pollTarget);
    void HandleQueryFailure(const std::string& jobId, const PluginExecutionTarget& target);
    BindingUpdate ApplyQueryResult(const std::string& jobId, const ExecutionQueryResult& queryResult);
    BindingUpdate FailTask(const std::string& jobId, const std::string& errorMessage);
    void PublishUpdate(BindingUpdate update);
    void CleanupTerminalNoLock(std::chrono::steady_clock::time_point now);
    void MarkTerminalNoLock(OwnedTaskBinding* binding, BindingUpdate* update);

    TaskCoordinatorOptions m_options;
    ExecutionCapacity& m_capacity;
    SelectTargetFunction m_selectTarget;
    StartExecutionFunction m_startExecution;
    QueryExecutionFunction m_queryExecution;

    mutable bthread::Mutex m_mutex;
    bthread::ConditionVariable m_bindingCondition;
    std::unordered_map<std::string, OwnedTaskBinding> m_bindings;
    std::deque<std::string> m_terminalOrder;
    std::size_t m_totalResultBytes = 0;
    EventCallback m_eventCallback;
    InstanceUnhealthyCallback m_instanceUnhealthyCallback;

    std::atomic<bool> m_running{false};
    bool m_monitorStarted = false;
    bthread_t m_monitorBthread{};
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;
};

}  // namespace dcp

#endif  // DCP_WORKER_TASK_TASK_COORDINATOR_H

/**
 * @file TaskService.h
 * @brief Worker 异步计算与本地容量门禁
 */

#ifndef DCP_PLATFORM_RUNTIME_TASK_TASK_SERVICE_H
#define DCP_PLATFORM_RUNTIME_TASK_TASK_SERVICE_H

#include <chrono>
#include <cstddef>
#include <memory>
#include <vector>

#include "common/Execution/ChildInvocation.h"
#include "common/Execution/ExecutionState.h"
#include "core/task/TaskTypes.h"
#include "runtime/execution/PluginService.h"

namespace dcp {

/** @brief 执行运行时的容量与停止等待策略；核心准入只消费实际任务容量。 */
struct TaskServiceOptions
{
    std::size_t maxTasks = 4;
    std::size_t maxComputeTasks = 4;
    std::size_t maxScopeRecords = 65536;
    std::chrono::milliseconds shutdownTimeout{5000};
};

/** @brief 以 RAII permit 约束 Worker 异步 Calculate 在途请求 */
class TaskService
{
public:
    TaskService(TaskServiceOptions options, PluginService& plugins);
    ~TaskService();

    TaskService(const TaskService&) = delete;
    TaskService& operator=(const TaskService&) = delete;

    bool Start();
    /** @brief 启动前装配节点及当前控制代次；生产 scope 必须在本地登记后才能派生子调用。 */
    void ConfigureScopes(
        std::string nodeInstanceId, std::function<std::string()> controlInstanceId,
        execution_contract::TaskExecutionAuthorizer authorize
    );
    using ExecutionQueryPort = std::function<std::optional<
        execution_contract::ExecutionState>(const worker::RuntimeToken&, const execution_contract::TaskScope&)>;
    using ExecutionCancelPort = std::function<
        bool(const worker::RuntimeToken&, const execution_contract::TaskScope&, execution_contract::ExecutionCode)>;
    using ExecutionReportPort = std::function<bool(const execution_contract::ExecutionState&)>;
    /** @brief 启动前装配纯值状态端口；所有阻塞RPC在账本锁外执行。
     * 端口异常隔离并保留事实重试；Stop须等执行/传输排空与最终报告确认，失败可重试。
     */
    void ConfigureLifecycle(ExecutionQueryPort query, ExecutionCancelPort cancel, ExecutionReportPort report);
    bool ReportExecutionState(execution_contract::ExecutionState state);
    std::optional<execution_contract::ExecutionState> QueryExecutionState(const execution_contract::TaskScope& scope
    ) const;
    /** @brief 运维读取当前尚保留的执行事实；结果拥有全部字段，不参与授权或调度。 */
    std::vector<execution_contract::ExecutionState> ExecutionStates() const;
    bool CancelExecution(const execution_contract::TaskScope& scope, execution_contract::ExecutionCode reason);
    std::optional<execution_contract::ExecutionOutcome> ValidateCaller(const execution_contract::TaskScope& caller
    ) const;
    /** @brief 核对本机绑定并领取一次执行权，拒绝同 scope 重送；成功时缩短剩余期限。 */
    std::optional<execution_contract::ExecutionOutcome> AuthorizeExecution(
        execution_contract::ExecutionInvocation& metadata, std::size_t inputBytes
    );
    /** @brief 关闭计算接纳，不等待已接纳计算 */
    void Close();
    /** @brief 串行请求停止并等待真实执行/回调排空；false表示未排空，保留状态与资源并允许重试。
     * PluginService、目录与状态端口的所有者必须持续到排空；不能在自身完成回调中等待本方法。
     */
    bool Stop();
    /** @brief Permit 覆盖发起、完成通知及清理尾部；允许内联完成 */
    /** @brief 执行业务字节，不解释 JSON；deadline 为本跳到达时建立的单调时钟期限。 */
    void ExecuteAsync(
        execution_contract::ExecutionInvocation invocation, worker::TimePoint deadline,
        execution_contract::ExecutionDone done
    );
    TaskServiceState GetState() const;
    std::size_t ActiveTaskCount() const;
    std::size_t MaxTaskCount() const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_RUNTIME_TASK_TASK_SERVICE_H

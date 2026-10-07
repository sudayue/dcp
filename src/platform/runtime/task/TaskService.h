/**
 * @file TaskService.h
 * @brief Worker 异步计算与本地容量门禁
 */

#ifndef DCP_PLATFORM_RUNTIME_TASK_TASK_SERVICE_H
#define DCP_PLATFORM_RUNTIME_TASK_TASK_SERVICE_H

#include <memory>

#include "common/Execution/ChildInvocation.h"
#include "common/Execution/ExecutionState.h"
#include "core/task/TaskTypes.h"
#include "runtime/execution/PluginService.h"

namespace dcp {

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
    /** @brief 启动前装配纯值状态端口；所有阻塞RPC在账本锁外执行。 */
    void ConfigureLifecycle(ExecutionQueryPort query, ExecutionCancelPort cancel, ExecutionReportPort report);
    bool ReportExecutionState(execution_contract::ExecutionState state);
    std::optional<execution_contract::ExecutionState> QueryExecutionState(const execution_contract::TaskScope& scope
    ) const;
    bool CancelExecution(const execution_contract::TaskScope& scope, execution_contract::ExecutionCode reason);
    std::optional<execution_contract::ExecutionOutcome> ValidateCaller(const execution_contract::TaskScope& caller
    ) const;
    /** @brief 核对本机绑定并领取一次执行权，拒绝同 scope 重送；成功时缩短剩余期限。 */
    std::optional<execution_contract::ExecutionOutcome> AuthorizeExecution(
        execution_contract::ExecutionInvocation& metadata, std::size_t inputBytes
    );
    /** @brief 关闭计算接纳，不等待已接纳计算 */
    void Close();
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

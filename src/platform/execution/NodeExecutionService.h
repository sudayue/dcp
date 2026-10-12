/**
 * @file NodeExecutionService.h
 * @brief Worker 异步计算与本地容量门禁
 */

#ifndef DCP_PLATFORM_EXECUTION_NODE_EXECUTION_SERVICE_H
#define DCP_PLATFORM_EXECUTION_NODE_EXECUTION_SERVICE_H

#include <chrono>
#include <cstddef>
#include <memory>
#include <vector>

#include "ExecutionTypes.h"
#include "NodeExecutionOptions.h"
#include "PluginService.h"
#include "contracts/ExecutionContract.h"
#include "transport/TaskExecution.h"

namespace dcp {

/** @brief 以 RAII permit 约束 Worker 异步 Calculate 在途请求 */
class NodeExecutionService
{
public:
    /** @brief 本机转发任务；拥有准入、准确插件预留和通信尾部，不拥有中间正文。 */
    class Task final
    {
    public:
        const node_execution::PluginTarget& Target() const noexcept;
        const execution_contract::ExecutionAuthorization& Metadata() const noexcept;
        node_execution::TimePoint Deadline() const noexcept;
        /** @brief 领取一次下游派发权；真实尾部仍由本任务记录持有。 */
        bool Begin();
        /** @brief 按准确插件实例收敛传输故障，保留原诊断与执行事实。 */
        TaskReport ClassifyFailure(TaskReport report);
        void Complete(TaskReport report);

    private:
        friend class NodeExecutionService;
        struct Impl;
        explicit Task(std::shared_ptr<Impl> impl);
        std::shared_ptr<Impl> m_impl;
    };
    /** @brief 正文接收前预留并确认固定执行绑定；中转关闭之前保留成功记录。 */
    std::variant<std::shared_ptr<Task>, TaskReport> PrepareTask(
        execution_contract::ExecutionAuthorization metadata, node_execution::TimePoint deadline
    );
    NodeExecutionService(NodeExecutionOptions options, PluginService& plugins);
    ~NodeExecutionService();

    NodeExecutionService(const NodeExecutionService&) = delete;
    NodeExecutionService& operator=(const NodeExecutionService&) = delete;

    bool Start();
    /** @brief 启动前装配节点及当前控制代次；生产 taskId 必须在本地登记后才能派生子调用。 */
    void ConfigureTasks(
        std::string nodeInstanceId, std::function<std::string()> controlInstanceId,
        execution_contract::TaskExecutionAuthorizer authorize
    );
    using ExecutionQueryPort = std::function<
        std::optional<execution_contract::ExecutionState>(const node_execution::RuntimeToken&, const std::string&)>;
    using ExecutionCancelPort =
        std::function<bool(const node_execution::RuntimeToken&, const std::string&, execution_contract::ExecutionCode)>;
    using ExecutionReportPort = std::function<bool(const execution_contract::ExecutionState&, const std::string&)>;
    /** @brief 启动前装配纯值状态端口；所有阻塞RPC在账本锁外执行。
     * 端口异常隔离并保留事实重试；Stop须等执行/传输排空与最终报告确认，失败可重试。
     * 状态端口不得等待当前服务排空；查询/重试由服务拥有的有界工作线程执行。
     */
    void ConfigureLifecycle(ExecutionQueryPort query, ExecutionCancelPort cancel, ExecutionReportPort report);
    bool ReportExecutionState(execution_contract::ExecutionState state, const std::string& reporterInstanceId = {});
    std::optional<execution_contract::ExecutionState> QueryExecutionState(const std::string& taskId) const;
    /** @brief 运维读取当前尚保留的执行事实；结果拥有全部字段，不参与授权或调度。 */
    std::vector<execution_contract::ExecutionState> ExecutionStates() const;
    bool CancelExecution(const std::string& taskId, execution_contract::ExecutionCode reason);
    std::optional<execution_contract::ExecutionOutcome> ValidateCaller(
        const std::string& taskId, const std::string& requesterInstanceId = {}
    ) const;
    /** @brief 校验真实父实例后填写本跳及控制转发身份，阻塞边界后仍须复核。 */
    std::optional<execution_contract::ExecutionOutcome> PrepareChild(execution_contract::ChildInvocation& invocation
    ) const;
    std::optional<execution_contract::ExecutionOutcome> PrepareChild(execution_contract::ChildCallMetadata& metadata
    ) const;
    /** @brief 核对本机绑定并领取一次执行权，拒绝同 taskId 重送；成功时缩短剩余期限。 */
    std::optional<execution_contract::ExecutionOutcome> AuthorizeExecution(
        execution_contract::ExecutionAuthorization& metadata
    );
    /** @brief 关闭计算接纳，不等待已接纳计算 */
    void Close();
    /** @brief 串行请求停止并等待真实执行/回调排空；false表示未排空，保留状态与资源并允许重试。
     * PluginService、目录与状态端口的所有者必须持续到排空；不能在自身完成回调中等待本方法。
     */
    bool Stop();
    /** @brief 使用整代首次停止的期限；超期保留执行/报告资源，可在退出后重试。 */
    bool StopUntil(node_execution::TimePoint deadline);
    /** @brief Permit 覆盖发起、完成通知及清理尾部；允许内联完成 */
    /** @brief 执行业务字节，不解释 JSON；deadline 为本跳到达时建立的单调时钟期限。 */
    void ExecuteAsync(
        execution_contract::BoundExecution invocation, node_execution::TimePoint deadline,
        execution_contract::ExecutionDone done
    );
    NodeExecutionState GetState() const;
    std::size_t ActiveTaskCount() const;
    std::size_t MaxTaskCount() const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_NODE_EXECUTION_SERVICE_H

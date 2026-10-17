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
#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "contracts/ExecutionState.h"
#include "transport/TaskExecution.h"

namespace dcp {
struct TaskStreamChildRequest;
using TaskBindingConfirmer = std::function<std::optional<
    execution_contract::
        ExecutionOutcome>(const execution_contract::ExecutionAssignment&, std::chrono::steady_clock::time_point&)>;

/** @brief 以 RAII permit 约束 Worker 异步 Calculate 在途请求 */
class NodeExecutionService
{
    struct Call;

public:
    /** @brief 投递事实独立于业务终态与真实执行退出；任何阶段均不自动重投。
     * Cancelled 只证明投递结束；是否已授权及实际退出继续由执行账本独立维护。
     */
    enum class TaskDeliveryState
    {
        kPrepared,
        kQueued,
        kOffered,
        kReceiving,
        kInputReady,
        kAuthorized,
        kResultReceived,
        kReported,
        kCancelled,
    };
    /** @brief 本机转发任务；拥有准入、准确插件预留和通信尾部，不拥有中间正文。 */
    class Task final
    {
    public:
        const node_execution::PluginTarget& Target() const noexcept;
        const execution_contract::ExecutionAssignment& Metadata() const noexcept;
        node_execution::TimePoint Deadline() const noexcept;
        /** @brief 领取一次下游派发权；真实尾部仍由本任务记录持有。 */
        bool Begin();
        /** @brief 按准确插件实例收敛传输故障，保留原诊断与执行事实。 */
        TaskReport ClassifyFailure(TaskReport report);
        /** @brief 来源已完整校验结果，或中转已收到可信ACK时记录唯一交付元数据。
         * 只能由正式载荷机制调用；通信超时、断流和解码合成错误不得进入本接口。
         */
        void RecordDelivery(TaskReport report);
        void Complete(TaskReport report);

    private:
        friend class NodeExecutionService;
        explicit Task(std::shared_ptr<Call> call);
        std::shared_ptr<Call> m_call;
    };
    /** @brief 正文接收前预留并确认固定执行绑定；中转关闭之前保留成功记录。 */
    std::variant<std::shared_ptr<Task>, TaskReport> PrepareTask(
        execution_contract::ExecutionAssignment metadata, node_execution::TimePoint deadline
    );
    /** @brief 发布已预留任务；账本仅借用任务，调用方须拥有任务与传输连接至真实尾部。
     * cancelDelivery 在锁外调用，闭包不得强拥有任务形成账本循环。
     */
    bool PublishTask(std::shared_ptr<Task> task, std::function<void()> cancelDelivery = {});
    /** @brief 当前准确实例领取一次任务；每实例至多一个等待，期限最多为当前时刻后30秒。
     * 超时、停止或实例失效返回明确失败；领取后失联不恢复为待领取。
     */
    std::variant<std::shared_ptr<Task>, execution_contract::ExecutionOutcome> FetchTask(
        const node_execution::RuntimeToken& plugin, node_execution::TimePoint deadline,
        std::function<bool()> cancelled = {}, const std::string& fetchId = {}
    );
    /** @brief 查询原领取请求；同锁返回未连接的原任务或原等待仍在进行的事实，不创建投递。 */
    std::optional<std::shared_ptr<Task>> QueryTaskOffer(
        const node_execution::RuntimeToken& plugin, const std::string& fetchId, bool* fetchPending = nullptr
    ) const;
    /** @brief 精确实例一次建立输入传输；只允许已经领取的任务。 */
    bool ConnectTask(const std::string& taskId, const std::string& pluginInstanceId);
    /** @brief 已完整交付结果的元数据确认；同一报告重复确认，冲突和旧实例拒绝。
     * 迟到报告可取得确认，但不能覆盖已经确定的取消或失败终态。
     */
    bool ReportTaskResult(const std::string& taskId, const std::string& pluginInstanceId, const TaskReport& report);
    /** @brief 确认丢失时查询原任务的投递事实；缺失不授权新建或重投。 */
    std::optional<TaskDeliveryState> QueryDelivery(
        const std::string& taskId, const std::string& pluginInstanceId, bool* executionAuthorized = nullptr
    ) const;
    /** @brief 返回冻结的绑定与业务元数据，剩余期限按当前时刻缩短；不拥有任何正文。 */
    std::optional<execution_contract::ExecutionAssignment> QueryTask(
        const std::string& taskId, const std::string& pluginInstanceId
    ) const;
    /** 判断执行状态报告是否属于本机插件，包括近期已确认的 Drained 重试。 */
    bool OwnsExecutionReport(const std::string& taskId, const std::string& pluginInstanceId) const;
    NodeExecutionService(NodeExecutionOptions options, PluginService& plugins);
    ~NodeExecutionService();

    NodeExecutionService(const NodeExecutionService&) = delete;
    NodeExecutionService& operator=(const NodeExecutionService&) = delete;

    bool Start();
    /** @brief 启动前装配节点及当前控制代次；生产 taskId 必须在本地登记后才能派生子调用。 */
    void ConfigureTasks(
        std::string nodeInstanceId, std::function<std::string()> controlInstanceId, TaskBindingConfirmer authorize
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
    /** @brief 校验父任务调用权并返回其真实绑定；不构造业务输入或子调用。 */
    std::variant<execution_contract::ExecutionBinding, execution_contract::ExecutionOutcome> ResolveCaller(
        const std::string& taskId, const std::string& requesterInstanceId = {}
    ) const;
    /** @brief 校验真实父实例后填写本跳及控制转发身份，阻塞边界后仍须复核。 */
    std::optional<execution_contract::ExecutionOutcome> PrepareChild(dcp::TaskStreamChildRequest& invocation) const;
    /** @brief 核对本机绑定并领取一次执行权，拒绝同 taskId 重送；成功时缩短剩余期限。 */
    std::optional<execution_contract::ExecutionOutcome> ClaimExecution(
        const execution_contract::ExecutionReference& reference, node_execution::TimePoint& deadline
    );
    /** @brief 关闭计算接纳，不等待已接纳计算 */
    void Close();
    /** @brief 串行请求停止并等待真实执行/回调排空；false表示未排空，保留状态与资源并允许重试。
     * PluginService、目录与状态端口的所有者必须持续到排空；不能在自身完成回调中等待本方法。
     */
    bool Stop();
    /** @brief 使用整代首次停止的期限；超期保留执行/报告资源，可在退出后重试。 */
    bool StopUntil(node_execution::TimePoint deadline);
    NodeExecutionState GetState() const;
    std::size_t ActiveTaskCount() const;
    /** @brief 当前持有实例领取权的请求数量，供长轮询容量观测。 */
    std::size_t WaitingFetchCount() const;
    /** @brief 同一账本同步边界采样的投递事实，只用于运维。 */
    NodeTaskDeliverySnapshot CaptureDeliverySnapshot() const;
    std::size_t MaxTaskCount() const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_NODE_EXECUTION_SERVICE_H

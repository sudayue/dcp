/**
 * @file NodeExecutionService.h
 * @brief 节点执行授权、活动许可与真实退出。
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

/** @brief 约束本机通信与业务活动容量，并独立维护执行授权、结果确认与真实退出。 */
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
        kReceiving,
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
        /** @brief 由已解析流头与准确实例固定配置构造传输合同。 */
        TaskStreamContract Contract() const;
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
        // 仅由 BeginDelivery 在账本同步边界消费派发权。
        bool Begin();
        std::shared_ptr<Call> m_call;
    };
    /** @brief 正文接收前预留并确认固定执行绑定；失败直接返回且不发布新任务记录。
     * 成功句柄及记录在同一提交边界发布；中转关闭之前保留成功记录。
     */
    std::variant<std::shared_ptr<Task>, TaskReport> PrepareTask(
        execution_contract::ExecutionAssignment metadata, std::size_t inputSize, node_execution::TimePoint deadline
    );
    /** @brief 同锁登记一次正向投递并消费下游派发权；失败时不得发出请求。
     * cancelDelivery 在锁外调用，捕获不得强拥有任务形成账本循环。
     * 取消可在本方法返回前执行；调用方须先建立被捕获的取消状态，并持有任务至实际通信尾部。
     */
    bool BeginDelivery(std::shared_ptr<Task> task, std::function<void()> cancelDelivery = {});
    /** @brief 已完整交付结果的元数据确认；同一报告重复确认，冲突和旧实例拒绝。
     * 迟到报告可取得确认，但不能覆盖已经确定的取消或失败终态。
     */
    bool ReportTaskResult(const std::string& taskId, const std::string& pluginInstanceId, const TaskReport& report);
    /** @brief 确认丢失时查询原任务的投递事实；缺失不授权新建或重投。 */
    std::optional<TaskDeliveryState> QueryDelivery(const std::string& taskId, const std::string& pluginInstanceId)
        const;
    /** @brief 返回冻结的绑定与业务元数据；不拥有正文或执行期限。 */
    std::optional<execution_contract::ExecutionAssignment> QueryTask(
        const std::string& taskId, const std::string& pluginInstanceId
    ) const;
    /** 判断执行状态报告是否属于本机插件，包括近期已确认的 Drained 重试。 */
    bool OwnsExecutionReport(const std::string& taskId, const std::string& pluginInstanceId) const;
    NodeExecutionService(NodeExecutionOptions options, PluginService& plugins);
    ~NodeExecutionService();

    NodeExecutionService(const NodeExecutionService&) = delete;
    NodeExecutionService& operator=(const NodeExecutionService&) = delete;

    /** @brief 将本代准入置为 Running，并按已装配端口启动有界事实观察线程。
     * Running 时幂等成功；Stopping/Stopped 不可重启。线程创建失败关闭准入，调用方仍须 Stop 排空。
     * 与 Stop 串行协调，不在服务内部锁中调用外部端口。
     */
    bool Start();
    /** @brief 启动前装配节点及可信会话确认的当前控制代次；缺失期间返回空字符串。
     * 控制代次更换只允许退役已真实排空且结果/插件报告已收敛的旧记录，不是原控制端确认或执行退出证明。
     * 生产 taskId 必须在本地登记后才能派生子调用。
     */
    void ConfigureTasks(
        std::string nodeInstanceId, std::function<std::string()> controlInstanceId, TaskBindingConfirmer authorize
    );
    using ExecutionQueryPort = std::function<
        std::optional<execution_contract::ExecutionState>(const node_execution::RuntimeToken&, const std::string&)>;
    using ExecutionCancelPort =
        std::function<bool(const node_execution::RuntimeToken&, const std::string&, execution_contract::ExecutionCode)>;
    using ExecutionReportPort = std::function<bool(const execution_contract::ExecutionState&, const std::string&)>;
    /** @brief 启动前装配纯值状态端口；所有阻塞RPC在账本锁外执行。
     * 端口异常隔离并保留事实重试；Stop须等执行/传输排空与最终报告确认或原控制代次已可信退役，失败可重试。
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
    /** @brief 核对本机绑定并领取一次执行权，拒绝同 taskId 重送；成功时缩短剩余期限。
     * @details 仅在输入完整接收后的可信入口调用；成功不代表算法已完成。
     * 授权响应丢失只能查询原任务事实，不能再次投递或执行；deadline 是本跳已有绝对期限的输入/输出。
     */
    std::optional<execution_contract::ExecutionOutcome> ClaimExecution(
        const execution_contract::ExecutionReference& reference, node_execution::TimePoint& deadline
    );
    /** @brief 为已授权任务申请本轮活动许可；同序号幂等，等待不消耗节点或实例活动额度。 */
    execution_contract::ExecutionActivityResult AcquireActivity(
        const execution_contract::ExecutionActivityRequest& request
    );
    /** @brief 查询原许可并推进可运行候选；不建立新的许可序号。 */
    execution_contract::ExecutionActivityResult QueryActivity(
        const execution_contract::ExecutionActivityRequest& request
    );
    /** @brief 幂等归还准确许可；允许释放先到建立墓碑，停止期间仍可收尾。 */
    execution_contract::ExecutionActivityResult ReleaseActivity(
        const execution_contract::ExecutionActivityRequest& request
    );
    /** @brief 关闭新任务与活动申请，不等待已接纳执行。 */
    void Close();
    /** @brief 串行请求停止并等待真实执行/回调排空；false表示未排空，保留状态与资源并允许重试。
     * PluginService、目录与状态端口的所有者必须持续到排空；不能在自身完成回调中等待本方法。
     */
    bool Stop();
    /** @brief 使用整代首次停止的期限；超期保留执行/报告资源，可在退出后重试。 */
    bool StopUntil(node_execution::TimePoint deadline);
    NodeExecutionState GetState() const;
    std::size_t ActiveTaskCount() const;
    /** @brief 同一账本同步边界采样的投递事实，只用于运维。 */
    NodeTaskDeliverySnapshot CaptureDeliverySnapshot() const;
    std::size_t MaxTaskCount() const;
    /** @brief 本机实际业务活动容量，独立于通信会话数。 */
    std::size_t MaxActiveExecutionCount() const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_NODE_EXECUTION_SERVICE_H

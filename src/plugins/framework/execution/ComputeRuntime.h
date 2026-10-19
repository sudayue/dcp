/**
 * @file ComputeRuntime.h
 * @brief Plugin 进程有界异步计算运行时
 */

#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_COMPUTE_RUNTIME_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_COMPUTE_RUNTIME_H

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "PluginExecutionLimits.h"
#include "PluginShutdown.h"
#include "RuntimeActivity.h"
#include "RuntimeAdmission.h"
#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "plugins/framework/PluginExecutor.h"
#include "transport/TaskExecution.h"

namespace dcp::plugin {

enum class ComputeRuntimeState
{
    kRunning,
    kFaulted,
    kStopping,
    kStopped,
};

/** @brief 同一同步边界内取得的槽位、排队输入和状态；running 包含尚未排空的完成回调。 */
struct ComputeRuntimeSnapshot
{
    ComputeRuntimeState state;
    std::size_t running;
    std::size_t queued;
    std::size_t queuedSize;  ///< 排队正文占用容量，单位字节。
    std::size_t timedOutRunning = 0;
    std::size_t rejectedInputs = 0;
    std::size_t rejectedResults = 0;
    std::string recentError;
};

struct ComputeRuntimeOptions : PluginExecutionLimits
{
    std::string instanceId;
    /// 生产装配的固定操作容量；独立机制消费者为空时使用本机制固定总上限。
    std::vector<PluginOperationCapability> enabledOperations;
    std::size_t allowedThreads = 1;
    /// 0 表示禁用执行看门狗；执行仍由持有共享所有权的线程管理。
    std::chrono::milliseconds executionTimeout{120000};
    std::chrono::milliseconds shutdownTimeout{5000};
    std::shared_ptr<PluginShutdown> shutdown = std::make_shared<PluginShutdown>();
    /// 与 Workflow 共用；未装配时创建本实例自己的 maxRunning 容量。
    std::shared_ptr<RuntimeActivity> activity;
    std::shared_ptr<RuntimeAdmission> admission;
};

/** @brief 拥有排队输入、实际执行和完成责任；超时回包不释放真实执行槽 */
class ComputeRuntime final
{
public:
    using Outcome = ExecutorOutcome;

    ComputeRuntime(std::unique_ptr<PluginExecutor> executor, ComputeRuntimeOptions options);
    ~ComputeRuntime();

    ComputeRuntime(const ComputeRuntime&) = delete;
    ComputeRuntime& operator=(const ComputeRuntime&) = delete;

    /** @brief 接纳或立即拒绝计算，不等待执行槽及算法结果 */
    void CalculateAsync(ExecutionRequest request, ExecutorDone done);

    /**
     * @brief 按单次预算接纳计算；排队过期不调用算法，运行过期只取走完成权。
     * @note 完成函数在锁外执行，允许立即执行；不得等待自身回调排空或销毁当前 Runtime。
     */
    void CalculateAsync(ExecutionRequest request, PluginExecutionBudget budget, ExecutorDone done);
    /** @brief 接纳已完整拥有的内存或文件输入；文件在取得执行槽后按预算读取。
     * 排队按真实长度计费；任务记录持有文件至执行及通知尾部退出。
     */
    void CalculateTaskAsync(TaskRequest request, PluginExecutionBudget budget, ExecutorDone done);
    ComputeRuntimeSnapshot Snapshot() const;
    const PluginExecutionLimits& Limits() const noexcept;
    /** @brief 当前操作的实际固定结果上限；独立机制未配置该操作时使用总上限。 */
    std::size_t ResultLimit(std::string_view operation) const noexcept;
    /** @brief 核对机制与统一入口借用同一实例的准入、活动与停止对象。 */
    bool SharesState(const RuntimeAdmission& admission, const RuntimeActivity& activity, const PluginShutdown& shutdown)
        const noexcept;
    /** @brief 关闭新准入并请求结束排队及运行调用；不等待算法、通知捕获或退出报告释放。
     * 重复请求沿用共享停止信号的首次绝对期限，不延长等待预算。
     */
    void RequestStop();
    /** @brief 只请求准确任务结束；可先交付取消结果，算法/回调尾部仍持有实际槽。 */
    bool Cancel(const std::string& taskId, execution_contract::ExecutionCode reason);
    /** @brief 在首次停止期限内等待实际执行、完成回调及其捕获、最终退出报告和本机制线程排空。
     * 尚未请求停止或期限内未排空返回 false；true 才确认本机制不再借用执行器。
     * 并发等待串行完成同一代停止；不得在当前算法或完成回调中等待自身。
     */
    bool WaitStopped();
    /** @brief 请求停止并作有界等待；返回不提供排空成功证明，需确认时使用 WaitStopped。
     * 超期请求仍保活实际执行资源；调用方借用的依赖须覆盖真实尾部，不能因本方法返回而提前销毁。
     */
    void Stop();
    ComputeRuntimeState State() const;
    const std::string& InstanceId() const noexcept;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_FRAMEWORK_EXECUTION_COMPUTE_RUNTIME_H

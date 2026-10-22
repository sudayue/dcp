/**
 * @file ExecutionRuntime.h
 * @brief 插件 execution 内部的统一执行机制，正式装配由 PluginRuntime 完成
 */

#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_EXECUTION_RUNTIME_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_EXECUTION_RUNTIME_H

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>

#include "ChildCallSession.h"
#include "PluginExecutionLimits.h"
#include "PluginShutdown.h"
#include "RuntimeActivity.h"
#include "RuntimeAdmission.h"
#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "contracts/ExecutionState.h"
#include "contracts/PluginRegistration.h"
#include "plugins/framework/api/Plugin.h"
#include "transport/TaskExecution.h"

namespace dcp::plugin {

enum class ExecutionRuntimeState
{
    kRunning,
    kFaulted,
    kStopping,
    kStopped,
};

/** @brief 同一同步边界内取得的槽位、排队输入和状态；running 包含尚未排空的完成回调。 */
struct ExecutionRuntimeSnapshot
{
    ExecutionRuntimeState state;
    std::size_t running;
    std::size_t queued;
    std::size_t queuedSize;  ///< 排队输入逻辑长度合计，文件与内存同样计数，单位字节。
    std::size_t timedOutRunning = 0;
    std::size_t rejectedInputs = 0;
    std::size_t rejectedResults = 0;
    std::string recentError;
    std::size_t liveSessions = 0;
    std::size_t waiting = 0;
    std::size_t resumeQueued = 0;
    std::size_t inputSize = 0;
    std::size_t active = 0;
};

struct ExecutionRuntimeOptions : PluginExecutionLimits
{
    std::shared_ptr<memory::MemoryBudget> memoryBudget;
    std::size_t workingMemoryBytes = 0;
    bool workingMemoryIncludesInputAndResult = false;
    std::string instanceId;
    std::size_t allowedThreads = 1;
    /// 0 表示禁用执行看门狗；执行仍由持有共享所有权的线程管理。
    std::chrono::milliseconds executionTimeout{120000};
    std::chrono::milliseconds shutdownTimeout{5000};
    std::shared_ptr<PluginShutdown> shutdown = std::make_shared<PluginShutdown>();
    /// 仅供独立机制消费者装配本地额度；正式宿主使用执行节点的原子双层许可。
    std::shared_ptr<RuntimeActivity> activity;
    /// 实例唯一会话/持有输入准入；包括独立机制消费者在内均须显式装配。
    std::shared_ptr<RuntimeAdmission> admission;
    ChildCallOptions children;
    std::function<execution_contract::ExecutionActivityResult(const execution_contract::ExecutionActivityRequest&)>
        acquireActivity;
    std::function<execution_contract::ExecutionActivityResult(const execution_contract::ExecutionActivityRequest&)>
        queryActivity;
    std::function<execution_contract::ExecutionActivityResult(const execution_contract::ExecutionActivityRequest&)>
        releaseActivity;
};

/** @brief 拥有排队输入、实际执行和完成责任；超时回包不释放真实执行槽 */
class ExecutionRuntime final
{
public:
    using Outcome = ExecutorOutcome;

    ExecutionRuntime(std::shared_ptr<Plugin> executor, ExecutionRuntimeOptions options);
    ~ExecutionRuntime();

    ExecutionRuntime(const ExecutionRuntime&) = delete;
    ExecutionRuntime& operator=(const ExecutionRuntime&) = delete;

    /** @brief 接纳或立即拒绝计算，不等待执行槽及算法结果 */
    void CalculateAsync(PluginExecutionTask request, ExecutorDone done);

    /** @brief 按本次完整操作和预算接纳内存/文件输入；文件在取得活动槽后读取。
     * 排队过期不调用算法，运行过期只取走完成权；实际槽保留至算法和通知尾部退出。
     * 完成允许同步发生，不能在回调中等待自身排空或销毁当前 Runtime。
     */
    void CalculateAsync(PluginExecutionTask request, PluginExecutionBudget budget, ExecutorDone done);
    ExecutionRuntimeSnapshot Snapshot() const;
    const PluginExecutionLimits& Limits() const noexcept;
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
    ExecutionRuntimeState State() const;
    const std::string& InstanceId() const noexcept;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_FRAMEWORK_EXECUTION_EXECUTION_RUNTIME_H

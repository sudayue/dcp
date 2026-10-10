/** @brief 插件实例的统一执行入口，管理业务结果及请求真实尾部。 */
#ifndef DCP_PLUGIN_EXECUTION_PLUGIN_RUNTIME_H
#define DCP_PLUGIN_EXECUTION_PLUGIN_RUNTIME_H

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "ComputeRuntime.h"
#include "ExecutionTracker.h"
#include "RuntimeDrain.h"
#include "WorkflowRuntime.h"
#include "contracts/ExecutionContract.h"
#include "contracts/PluginContract.h"
#include "data/DataReadLease.h"
#include "data/ProducerDataStore.h"

namespace dcp::plugin {
/** @brief 返回拥有型读取租约；捕获通信所有者，不借用装配对象。 */
using PluginDataReader = data::DataReadPort;

struct PluginRuntimeOptions
{
    PluginDefinition descriptor;
    std::string instanceId;
    std::string instanceName;
    PluginCapabilities policy;
    execution_contract::TaskExecutionAuthorizer authorize;
    std::shared_ptr<ExecutionTracker> executions;
    std::shared_ptr<RuntimeAdmission> admission;
    std::shared_ptr<RuntimeActivity> activity;
    std::shared_ptr<PluginShutdown> shutdown;
    std::shared_ptr<data::ProducerDataStore> dataStore;
    PluginDataReader readData;
};

struct PluginRuntimeSnapshot
{
    ComputeRuntimeSnapshot compute{ComputeRuntimeState::kRunning, 0, 0, 0, 0, 0, 0, {}};
    WorkflowRuntimeSnapshot workflow;
    RuntimeAdmissionSnapshot admission;
    ExecutionTrackerSnapshot executions;
    data::ProducerDataSnapshot data;
    std::size_t activity = 0;
    bool stopping = false;
};

class PluginRuntime final
{
public:
    /** @brief 接管运行机制；它们必须与 options 使用同一实例及共享账本。 */
    PluginRuntime(
        std::unique_ptr<ComputeRuntime> compute, std::unique_ptr<WorkflowRuntime> workflow, PluginRuntimeOptions options
    );
    /** @brief 独立 Compute 消费者入口，创建并共享本实例准入与计算账本。 */
    PluginRuntime(
        std::unique_ptr<PluginExecutor> executor, ComputeRuntimeOptions options, PluginDefinition descriptor,
        std::string instanceName, execution_contract::TaskExecutionAuthorizer authorize
    );
    ~PluginRuntime();
    PluginRuntime(const PluginRuntime&) = delete;
    PluginRuntime& operator=(const PluginRuntime&) = delete;

    /** @brief 值合同执行；拥有输入，完成允许内联且只交付一次，期限包含授权和输入读取。
     * 完成回调不能调用等待自身排空的 Stop/WaitStopped 或销毁运行时。
     */
    void Execute(
        std::string expectedInstanceId, execution_contract::BoundExecution invocation,
        std::chrono::steady_clock::time_point deadline, execution_contract::ExecutionDone done
    );
    /** @brief RPC 原消息的独立预留，调用方持有到真实回复尾部。 */
    std::shared_ptr<RuntimeAdmissionLease> AcquireWireInput(std::size_t bytes);
    bool Cancel(const std::string& taskId, execution_contract::ExecutionCode reason);
    std::optional<execution_contract::ExecutionState> Find(const std::string& taskId) const;
    const PluginAdvertisement& Advertisement() const noexcept;
    const std::string& InstanceId() const noexcept;
    const std::string& InstanceName() const noexcept;
    PluginRuntimeSnapshot Snapshot() const;
    void RequestStop();
    bool WaitStopped();
    void Stop();

private:
    struct Request;
    void ValidateMechanisms() const;
    std::unique_ptr<ComputeRuntime> m_compute;
    std::unique_ptr<WorkflowRuntime> m_workflow;
    PluginRuntimeOptions m_options;
    PluginAdvertisement m_advertisement;
    RuntimeDrain m_drain;
};
}  // namespace dcp::plugin
#endif

/** @brief Plugin 输入结果约束与执行容量状态 */
#ifndef DCP_PLUGINS_CORE_PLUGIN_EXECUTION_STATE_H
#define DCP_PLUGINS_CORE_PLUGIN_EXECUTION_STATE_H
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "common/Execution/ExecutionContract.h"
#include "PluginExecutor.h"

namespace dcp::plugin {
struct PluginExecutionLimits
{
    std::size_t maxRunning = 1;
    std::size_t maxQueued = 64;
    std::size_t maxPayloadBytes = 16 * 1024 * 1024;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
};
enum class PluginRuntimeState
{
    kRunning,
    kFaulted,
    kStopping,
    kStopped,
};

/** @brief 由运行时在同一互斥量下访问；超时故障不归还真实执行槽位 */
class PluginExecutionState
{
public:
    explicit PluginExecutionState(PluginExecutionLimits limits);
    std::optional<std::string> ValidateInput(std::string_view payload) const;
    execution_contract::ExecutionOutcome MapResult(PluginExecuteResult result) const;
    bool Queue();
    bool CanRun() const;
    /** @brief 离开等待队列，运行态且有容量时占用执行槽位 */
    bool Start();
    /** @brief 实际执行退出或线程启动失败后归还槽位 */
    void Finish();
    void Fault();
    void Stop();
    void MarkStopped();
    bool IsDrained() const;
    PluginRuntimeState State() const;
    std::size_t RunningCount() const;
    std::size_t WaitingCount() const;

private:
    PluginExecutionLimits m_limits;
    std::size_t m_running = 0;
    std::size_t m_waiting = 0;
    PluginRuntimeState m_state = PluginRuntimeState::kRunning;
};
}  // namespace dcp::plugin
#endif

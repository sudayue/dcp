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
/**
 * @brief Plugin 执行容量与输入输出边界（归一化后的最终生效值）
 *
 * `0` 的含义按层区分，不得跳层猜测：
 *
 * | 层 | `maxRunning == 0` | `maxQueued == 0` |
 * |---|---|---|
 * | `PluginProcessConfig`（YAML / CLI） | 未配置 → 继承插件包声明 | 未配置 → 继承插件包声明 |
 * | `PluginHostAppBase::BuildRuntimeLocked` | 解析为包声明值 | 解析为包声明值 |
 * | 本结构（归一化后） | **非法**，构造 `PluginExecutionState` 抛异常 | 合法，表示**不允许排队** |
 *
 * 插件包侧（`HostExecutor` 与 `ModelExecutor` 的清单解析）已各自拒绝非正值，
 * 因此经正常装配链到达本结构时 `maxRunning` 必然为正；此处的校验用于兜住
 * 直接构造与未来新增的装配路径。
 */
struct PluginExecutionLimits
{
    /// 并发执行槽位数，必须大于 0
    std::size_t maxRunning = 1;
    /// 超出 `maxRunning` 后额外允许的等待队列深度；0 表示不允许排队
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
    /**
     * @brief 以归一化后的限制构造执行状态
     * @throws std::invalid_argument 当 `limits.maxRunning` 为 0 时。“0 = 继承包内声明”
     *   只在进程配置层成立，归一化后必须已是正值；不得在此静默改成 1 而掩盖
     *   “配置与插件包都未声明正值”的错误
     */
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

#include "PluginExecutionState.h"

#include <stdexcept>
#include <utility>

#include <nlohmann/json.hpp>

namespace dcp::plugin {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
PluginExecutionState::PluginExecutionState(PluginExecutionLimits limits) : m_limits(limits)
{
    // 归一化边界显式拒绝：静默改成 1 会掩盖“配置与插件包都未声明正值”的错误。
    // “0 = 继承包内声明”只在 PluginProcessConfig 层成立，由 PluginHostAppBase 负责解析；
    // 抛出后由 PluginHostAppBase::Start 的 catch 转为 ERRLOG + 启动失败回滚
    if (m_limits.maxRunning == 0) {
        throw std::invalid_argument("Plugin maxRunning 必须大于 0；0 的继承语义只在进程配置层解析");
    }
}

std::optional<std::string> PluginExecutionState::ValidateInput(std::string_view payloadJson) const
{
    if (payloadJson.empty() || payloadJson.size() > m_limits.maxPayloadBytes) {
        return "输入必须是大小受限的 JSON object";
    }
    const auto payload = nlohmann::json::parse(payloadJson, nullptr, false);
    if (payload.is_discarded() || !payload.is_object()) {
        return "输入必须是大小受限的 JSON object";
    }
    return std::nullopt;
}

ExecutionOutcome PluginExecutionState::MapResult(PluginExecuteResult result) const
{
    if (!result.success) {
        return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed,
                                        result.errorMessage.empty() ? "执行失败" : result.errorMessage);
    }
    // 先判尺寸再解析：超大结果不应付出 DOM 解析成本。执行器限制与 Runtime 限制可能不同，
    // Runtime 仍须自行把关
    if (result.resultJson.size() > m_limits.maxResultBytes) {
        return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "执行结果必须是大小受限的 JSON object");
    }
    const nlohmann::json output = nlohmann::json::parse(result.resultJson, nullptr, false);
    if (output.is_discarded() || !output.is_object()) {
        return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "执行结果必须是大小受限的 JSON object");
    }
    return ExecutionOutcome::Succeeded(std::move(result.resultJson), "ok");
}

bool PluginExecutionState::Queue()
{
    if (m_state != PluginRuntimeState::kRunning ||
        (m_running >= m_limits.maxRunning && m_waiting >= m_limits.maxQueued)) {
        return false;
    }
    ++m_waiting;
    return true;
}

bool PluginExecutionState::CanRun() const
{
    return m_running < m_limits.maxRunning;
}

bool PluginExecutionState::Start()
{
    if (m_waiting == 0) {
        return false;
    }
    --m_waiting;
    if (m_state != PluginRuntimeState::kRunning || !CanRun()) {
        return false;
    }
    ++m_running;
    return true;
}

void PluginExecutionState::Finish()
{
    if (m_running != 0) {
        --m_running;
    }
}

void PluginExecutionState::Fault()
{
    if (m_state == PluginRuntimeState::kRunning) {
        m_state = PluginRuntimeState::kFaulted;
    }
}

void PluginExecutionState::Stop()
{
    if (m_state != PluginRuntimeState::kStopped) {
        m_state = PluginRuntimeState::kStopping;
    }
}

void PluginExecutionState::MarkStopped()
{
    if (IsDrained()) {
        m_state = PluginRuntimeState::kStopped;
    }
}

bool PluginExecutionState::IsDrained() const
{
    return m_waiting == 0 && m_running == 0;
}

PluginRuntimeState PluginExecutionState::State() const
{
    return m_state;
}

std::size_t PluginExecutionState::RunningCount() const
{
    return m_running;
}

std::size_t PluginExecutionState::WaitingCount() const
{
    return m_waiting;
}
}  // namespace dcp::plugin

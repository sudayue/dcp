#ifndef DCP_PLUGINS_ACOUSTIC_PREPARED_FIELD_EXECUTOR_H
#define DCP_PLUGINS_ACOUSTIC_PREPARED_FIELD_EXECUTOR_H

#include <chrono>
#include <mutex>

#include "BellhopSolver.h"
#include "InputSnapshotWriter.h"
#include "application/AcousticConfiguration.h"
#include "plugins/framework/PluginExecutor.h"

namespace dcp::plugin {
/** @brief 公开单断面 Compute；只负责有界解析、原核求解、编码和诊断。 */
class PreparedFieldExecutor final : public PluginExecutor
{
public:
    explicit PreparedFieldExecutor(AcousticConfiguration configuration);
    ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) override;
    /** @brief Runtime 实际退出后关闭池及 IO；失败时本代对象须继续保活。 */
    bool Drain(std::chrono::steady_clock::time_point deadline);

private:
    AcousticConfiguration m_configuration;
    BellhopSolver m_solver;
    InputSnapshotWriter m_snapshots;
    std::mutex m_executionMutex;
};
}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_ACOUSTIC_PREPARED_FIELD_EXECUTOR_H
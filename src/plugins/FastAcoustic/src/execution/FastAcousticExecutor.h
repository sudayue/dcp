#ifndef DCP_PLUGINS_FAST_ACOUSTIC_EXECUTOR_H
#define DCP_PLUGINS_FAST_ACOUSTIC_EXECUTOR_H

#include <chrono>
#include <memory>
#include <mutex>

#include "application/FastAcousticConfiguration.h"
#include "plugins/framework/PluginExecutor.h"
#include "plugins/framework/execution/InputSnapshotWriter.h"

class ThreadPool;

namespace dcp::plugin {
/** @brief 公开单断面 Compute；只负责有界解析、原核求解、编码和诊断。 */
class FastAcousticExecutor final : public PluginExecutor
{
public:
    explicit FastAcousticExecutor(FastAcousticConfiguration configuration);
    ~FastAcousticExecutor() override;
    ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) override;
    /** @brief Runtime 实际退出后关闭池及 IO；失败时本代对象须继续保活。 */
    bool Drain(std::chrono::steady_clock::time_point deadline);

private:
    FastAcousticConfiguration m_configuration;
    std::unique_ptr<ThreadPool> m_threadPool;
    InputSnapshotWriter m_snapshots;
    std::mutex m_executionMutex;
};
}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FAST_ACOUSTIC_EXECUTOR_H
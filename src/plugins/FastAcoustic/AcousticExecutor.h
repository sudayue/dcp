#ifndef DCP_PLUGINS_FAST_ACOUSTIC_ACOUSTIC_EXECUTOR_H
#define DCP_PLUGINS_FAST_ACOUSTIC_ACOUSTIC_EXECUTOR_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

#include <nlohmann/json_fwd.hpp>

#include "plugins/framework/api/ExecutorOutcome.h"

class ThreadPool;

namespace dcp::fast_acoustic_plugin {

/** @brief 一次同步执行的资源与停止约束；停止入口仅在本次调用内借用，不保存在执行器中。 */
struct AcousticExecutionOptions
{
    std::size_t allowedThreads = 1;
    std::size_t maxResultBytes = 256 * 1024 * 1024;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
    std::function<bool()> stopRequested;
};

/** @brief 拥有最终载荷或失败，并保留本次求解及编码统计；结果只能移动。 */
struct AcousticExecutionResult
{
    plugin::ExecutorOutcome outcome{execution_contract::ExecutionFailure{}, {}};
    std::uint32_t actualThreads = 0;
    double solveMs = 0;
    double encodeMs = 0;
};

/** @brief 本代声学求解器，私有拥有共享池，原核及借用数据仅在同一次同步执行中存活。 */
class AcousticExecutor final
{
public:
    /** @brief 创建本代共享池；线程数须为原核 int 可表示的正数，失败由异常交付宿主初始化边界。 */
    explicit AcousticExecutor(std::size_t maxRunning);
    ~AcousticExecutor();
    AcousticExecutor(const AcousticExecutor&) = delete;
    AcousticExecutor& operator=(const AcousticExecutor&) = delete;

    /** @brief 接管已解析 DOM，完成一次求解及binary编码；请求停止不强制中断已经开始的原核。
     * @note 返回前全部编码借用退出，失败不交付部分载荷；不同请求可并发共享本代池。
     */
    AcousticExecutionResult Execute(nlohmann::json input, const AcousticExecutionOptions& options);
    /** @brief 关闭池并按宿主首次绝对期限排空；失败保留本代资源，不允许重新接纳或重启。 */
    bool DrainUntil(std::chrono::steady_clock::time_point deadline);

private:
    std::unique_ptr<ThreadPool> m_pool;
};

}  // namespace dcp::fast_acoustic_plugin

#endif

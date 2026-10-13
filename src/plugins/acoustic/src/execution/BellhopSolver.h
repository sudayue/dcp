#ifndef DCP_PLUGINS_ACOUSTIC_BELLHOP_SOLVER_H
#define DCP_PLUGINS_ACOUSTIC_BELLHOP_SOLVER_H

#include <chrono>
#include <cstddef>
#include <memory>

#include <nlohmann/json.hpp>

#include "plugins/framework/PluginExecutionContext.h"
#include "prepared_field/FastAcousticResult.h"

class ThreadPool;

namespace dcp::plugin {
/** @brief 一代插件独占一个常驻池；仅接受已验证 JSON，不保存请求借用。 */
class BellhopSolver final
{
public:
    explicit BellhopSolver(std::size_t threads);
    ~BellhopSolver();
    BellhopSolver(const BellhopSolver&) = delete;
    BellhopSolver& operator=(const BellhopSolver&) = delete;

    /** @brief 原核完成任务组和捕获排空后返回 TL；非法输入、容量和停止通过原核异常表达。 */
    prepared_field::FastAcousticResult Solve(
        const nlohmann::json& input, const PluginExecutionContext& context, std::size_t maxWorkBytes
    );
    /** @brief 宿主完成 Runtime 排空后关闭并等待常驻池；超时对象保持有效。 */
    bool Drain(std::chrono::steady_clock::time_point deadline);

private:
    std::unique_ptr<ThreadPool> m_pool;
};
}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_ACOUSTIC_BELLHOP_SOLVER_H
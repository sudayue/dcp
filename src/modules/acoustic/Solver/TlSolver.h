#ifndef DCP_ACOUSTIC_TL_SOLVER_H
#define DCP_ACOUSTIC_TL_SOLVER_H

#include <cstddef>
#include <functional>
#include <variant>

#include "FastAcousticInput.h"
#include "acoustic/SectionResult.h"

namespace dcp::acoustic {
/** @brief 本地执行预算；停止检查可从求解线程调用，必须线程安全，返回前所有线程退出。 */
struct SolverControl
{
    std::size_t maxThreads = 1;
    std::size_t maxWorkBytes = 256 * 1024 * 1024;
    std::function<bool()> shouldStop;
};
/** @brief 插件及本地测试使用的单断面求解；公共 SDK 通过 DCP 调用此能力。 */
class TlSolver final
{
public:
    /** @brief 消费已校验输入，返回实际坐标和完整后处理结果；停止检查抛异常视为求解失败。 */
    static std::variant<SectionResult, SolverFailure> Solve(FastAcousticInput input, const SolverControl& control = {});
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_TL_SOLVER_H

#ifndef DCP_ACOUSTIC_TL_SOLVER_H
#define DCP_ACOUSTIC_TL_SOLVER_H

#include <cstddef>
#include <functional>
#include <string>
#include <variant>

#include "SectionField.h"
#include "SectionInput.h"

namespace dcp::acoustic {
enum class SolverFailureCode
{
    kInvalidInput,
    kInputCapacityExceeded,
    kWorkCapacityExceeded,
    kCanceled,
    kNumericalError
};
struct SolverFailure
{
    SolverFailureCode code;
    std::string message;
};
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
    /** @brief 接管输入并检查、转换、求解与后处理；失败不返回部分场，bad_alloc 传播到运行时边界。
     * @param input 自有物理输入，建议移动交付大数组；借用及工作线程均不越过本次调用。
     * @param control 独立调用预算，shouldStop 必须线程安全，抛异常视为求解失败。
     * @return 自有实际坐标、TL 与有效参数，或明确失败。 */
    static std::variant<SectionField, SolverFailure> Solve(SectionInput input, const SolverControl& control = {});
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_TL_SOLVER_H

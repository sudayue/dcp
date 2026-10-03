#ifndef DCP_ACOUSTIC_FAST_ACOUSTIC_INPUT_H
#define DCP_ACOUSTIC_FAST_ACOUSTIC_INPUT_H

#include <memory>
#include <string>
#include <variant>

#include "acoustic/SectionTask.h"

namespace dcp::acoustic {
enum class SolverFailureCode
{
    kInvalidInput,
    kCapacityExceeded,
    kCanceled,
    kNumericalError
};
struct SolverFailure
{
    SolverFailureCode code;
    std::string message;
};
/** @brief 已校验并完成原引擎预处理的内存输入；独占内部对象，可移动，不可复制。 */
class FastAcousticInput final
{
public:
    ~FastAcousticInput();
    FastAcousticInput(FastAcousticInput&&) noexcept;
    FastAcousticInput& operator=(FastAcousticInput&&) noexcept;
    FastAcousticInput(const FastAcousticInput&) = delete;
    FastAcousticInput& operator=(const FastAcousticInput&) = delete;
    /** @brief 校验任务并建立求解不变量；预处理按 maxWorkBytes 预留，不访问文件或网络。 */
    static std::variant<FastAcousticInput, SolverFailure> Prepare(const SectionTask& task,
                                                                  std::size_t maxWorkBytes = 256 * 1024 * 1024);

private:
    struct Impl;
    explicit FastAcousticInput(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
    friend class TlSolver;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_FAST_ACOUSTIC_INPUT_H

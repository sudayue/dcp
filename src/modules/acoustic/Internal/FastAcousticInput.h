#ifndef DCP_ACOUSTIC_FAST_ACOUSTIC_INPUT_H
#define DCP_ACOUSTIC_FAST_ACOUSTIC_INPUT_H

#include <memory>
#include <string>
#include <variant>

#include "acoustic/InputContract.h"
#include "acoustic/TlSolver.h"

namespace dcp::acoustic {
/** @brief 已校验并完成原引擎预处理的内存输入；独占内部对象，可移动，不可复制。 */
class FastAcousticInput final
{
public:
    ~FastAcousticInput();
    FastAcousticInput(FastAcousticInput&&) noexcept;
    FastAcousticInput& operator=(FastAcousticInput&&) noexcept;
    FastAcousticInput(const FastAcousticInput&) = delete;
    FastAcousticInput& operator=(const FastAcousticInput&) = delete;
    /** @brief 转换已检查的物理输入；仅供 TlSolver 在预算通过后使用，不重复建立物理不变量。 */
    static std::variant<FastAcousticInput, SolverFailure> Prepare(
        const SectionInput& input, const InputContract& contract
    );

private:
    struct Impl;
    explicit FastAcousticInput(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
    friend class TlSolver;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_FAST_ACOUSTIC_INPUT_H

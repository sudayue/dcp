/** @brief 执行退出与逻辑结果的独立事实；不依赖同步或协议实现。 */
#ifndef DCP_COMMON_EXECUTION_EXECUTION_STATE_H
#define DCP_COMMON_EXECUTION_EXECUTION_STATE_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "ExecutionContract.h"

namespace dcp::execution_contract {

/** @brief Returned只证明业务返回，Drained另证明请求和完成捕获已销毁。 */
enum class ExecutionPhase
{
    kAccepted,
    kReturned,
    kDrained,
};

struct ExecutionProgress
{
    std::string stage;
    std::size_t completed = 0;
    std::size_t total = 0;
    /// 宿主按准确scope生成；0为尚未赋予版本的独立业务值，插件不能指定宿主版本。
    std::uint64_t revision = 0;
};
/** @brief 单份最新快照的共同边界；不接纳空阶段，total=0表示总量尚未知。 */
inline bool IsValidExecutionProgress(const ExecutionProgress& progress) noexcept
{
    return !progress.stage.empty() && progress.stage.size() <= 128 &&
           (progress.total == 0 || progress.completed <= progress.total);
}
/** @brief 过滤同scope迟到快照；未赋版本的独立消费者仍可正常更新，不能覆盖已有宿主版本。 */
inline bool IsNewerExecutionProgress(
    const ExecutionProgress& incoming, const std::optional<ExecutionProgress>& current
) noexcept
{
    if (!current) {
        return true;
    }
    if (incoming.revision == 0) {
        return current->revision == 0;
    }
    return incoming.revision > current->revision;
}

struct ExecutionState
{
    TaskScope scope;
    ExecutionPhase phase = ExecutionPhase::kAccepted;
    /// 正常缺失表示尚未交付逻辑结果；后续真实退出不改写该结果。
    std::optional<ExecutionCode> terminalCode;
    /// 与业务返回独立；请求取消不表示已退出。
    std::optional<ExecutionCode> stopReason;
    std::optional<ExecutionProgress> progress;
};

}  // namespace dcp::execution_contract
#endif  // DCP_COMMON_EXECUTION_EXECUTION_STATE_H

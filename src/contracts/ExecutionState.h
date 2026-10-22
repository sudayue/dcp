/** @file ExecutionState.h
 * @brief 返回、取消、退出和有限进度的共同状态值。
 */
#ifndef DCP_CONTRACTS_EXECUTION_STATE_H
#define DCP_CONTRACTS_EXECUTION_STATE_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "ExecutionCall.h"
#include "ExecutionOutcome.h"

namespace dcp::execution_contract {
/** @brief 同一准确任务的一次活动许可；与执行权和实际退出分别表达。 */
enum class ExecutionActivityPhase
{
    kWaiting,
    kAcquired,
    kReleased,
};

struct ExecutionActivityRequest
{
    ExecutionReference execution;
    std::uint64_t sequence = 0;
};

struct ExecutionActivityState
{
    std::uint64_t sequence = 0;
    ExecutionActivityPhase phase = ExecutionActivityPhase::kWaiting;
};

/** @brief 活动许可错误只携带失败事实与说明，不拥有业务成功正文。 */
struct ExecutionActivityError
{
    ExecutionFailure failure;
    std::string message;
};

/** @brief 返回许可事实或活动许可错误；两者均不表示业务完成或真实退出。 */
using ExecutionActivityResult = std::variant<ExecutionActivityState, ExecutionActivityError>;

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
inline bool IsValidExecutionProgress(std::string_view stage, std::size_t completed, std::size_t total) noexcept
{
    return !stage.empty() && stage.size() <= 128 && (total == 0 || completed <= total);
}
inline bool IsValidExecutionProgress(const ExecutionProgress& progress) noexcept
{
    return IsValidExecutionProgress(progress.stage, progress.completed, progress.total);
}
/** @brief 仅比较共享版本合同；零版本本地值不能覆盖已赋版本值，不应用或修改任何状态。 */
inline bool IsNewerProgressRevision(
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
    std::string taskId;
    ExecutionPhase phase = ExecutionPhase::kAccepted;
    /// 正常缺失表示尚未交付逻辑结果；后续真实退出不改写该结果。
    std::optional<ExecutionCode> terminalCode;
    /// 与业务返回独立；请求取消不表示已退出。
    std::optional<ExecutionCode> stopReason;
    std::optional<ExecutionProgress> progress;
};

}  // namespace dcp::execution_contract

#endif  // DCP_CONTRACTS_EXECUTION_STATE_H

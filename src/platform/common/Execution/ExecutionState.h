/** @brief 执行退出与逻辑结果的独立事实；不依赖同步或协议实现。 */
#ifndef DCP_COMMON_EXECUTION_EXECUTION_STATE_H
#define DCP_COMMON_EXECUTION_EXECUTION_STATE_H

#include <cstddef>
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
};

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

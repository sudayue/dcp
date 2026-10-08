#ifndef DCP_ACOUSTIC_SESSION_BUDGET_H
#define DCP_ACOUSTIC_SESSION_BUDGET_H

#include <cstddef>
#include <limits>
#include <optional>

#include "acoustic/Contract/CalculationError.h"

namespace dcp::acoustic {
// 六份输入覆盖准备、编码与 HTTP 暂存；四份额外结果覆盖 HTTP、protobuf 扩容与转换。
inline constexpr std::size_t kInputBufferCopies = 6;
inline constexpr std::size_t kResultBufferCopies = 4;
inline constexpr std::size_t kResultMetadataBytes = 32 * 1024;
/** @brief 对物理结果估计增加一次会话预留；用除法避免总字节数乘法溢出。 */
inline std::optional<CalculationError> CheckResultBudget(
    std::size_t physicalBytes, std::size_t taskCount, std::size_t maxResultBytes
)
{
    if (physicalBytes > std::numeric_limits<std::size_t>::max() - kResultMetadataBytes ||
        taskCount > std::numeric_limits<std::size_t>::max() - kResultBufferCopies ||
        physicalBytes + kResultMetadataBytes > maxResultBytes / (taskCount + kResultBufferCopies)) {
        return CalculationError{CalculationErrorCode::kCapacity, "按所选声速覆盖深度预留的总结果或单断面网格超过预算"};
    }
    return std::nullopt;
}
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_SESSION_BUDGET_H

#include "ExecutorResultPolicy.h"

#include <algorithm>
#include <string>

namespace dcp::plugin {
ExecutorOutcome BoundCandidateResult(ExecutorOutcome result, std::size_t maxResultBytes)
{
    using execution_contract::ExecutionCode;
    constexpr std::size_t kMaxCandidateMessageBytes = 4096;
    constexpr std::size_t kMaxCandidateDiagnosticsBytes = 64 * 1024;
    if (const auto* success = std::get_if<ExecutorSuccess>(&result.value)) {
        if (success->result.bytes.size() > maxResultBytes) {
            return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "执行结果超过大小限制");
        }
    } else {
        auto& failure = std::get<execution_contract::ExecutionFailure>(result.value);
        if (failure.code == ExecutionCode::kSucceeded) {
            failure.code = ExecutionCode::kInternal;
            result.message = "失败结果不能使用成功状态码";
        }
        if (failure.diagnostics.size() > std::min(maxResultBytes, kMaxCandidateDiagnosticsBytes)) {
            failure.diagnostics = std::string{};
        }
    }
    if (result.message.size() > kMaxCandidateMessageBytes) {
        result.message = result.message.substr(0, kMaxCandidateMessageBytes);
    }
    return result;
}
}  // namespace dcp::plugin

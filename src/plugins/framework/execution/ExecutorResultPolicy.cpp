#include "ExecutorResultPolicy.h"

#include <algorithm>
#include <string>

#include <butil/strings/string_util.h>

namespace dcp::plugin {
ExecutorOutcome BoundCandidateResult(ExecutorOutcome result, std::size_t maxResultSize)
{
    using execution_contract::ExecutionCode;
    constexpr std::size_t kMaxCandidateMessageBytes = 4096;
    constexpr std::size_t kMaxCandidateDiagnosticsBytes = 64 * 1024;
    if (const auto* success = std::get_if<ExecutorSuccess>(&result.value)) {
        if (success->Bytes().size() > maxResultSize) {
            return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "执行结果超过大小限制");
        }
    } else {
        auto& failure = std::get<execution_contract::ExecutionFailure>(result.value);
        if (failure.code == ExecutionCode::kSucceeded) {
            failure.code = ExecutionCode::kInternal;
            result.message = "失败结果不能使用成功状态码";
        }
        const auto diagnosticsLimit = std::min(maxResultSize, kMaxCandidateDiagnosticsBytes);
        if (failure.diagnostics.size() > diagnosticsLimit) {
            // 空字符串赋值可能保留旧堆缓冲；超限诊断必须真正销毁其存储。
            std::string{}.swap(failure.diagnostics);
        } else if (failure.diagnostics.capacity() > diagnosticsLimit) {
            // 作者也可能缩短过大字符串或 reserve 过量容量，元数据只延续其有界正文。
            std::string(failure.diagnostics.data(), failure.diagnostics.size()).swap(failure.diagnostics);
        }
    }
    if (result.message.capacity() > kMaxCandidateMessageBytes) {
        std::string bounded;
        if (result.message.size() > kMaxCandidateMessageBytes) {
            butil::TruncateUTF8ToByteSize(result.message, kMaxCandidateMessageBytes, &bounded);
        } else {
            bounded.assign(result.message.data(), result.message.size());
        }
        bounded.swap(result.message);
    }
    return result;
}
}  // namespace dcp::plugin

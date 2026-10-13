
#include "AcousticExecutor.h"

#include <algorithm>
#include <chrono>
#include <utility>
#include <variant>

#include "acoustic/Acoustic.h"
#include "acoustic_plugin/AcousticPlugin.h"
#include "acoustic_protocol/AcousticProtocol.h"
#include "contracts/PluginContract.h"

namespace dcp::plugin {
using execution_contract::ExecutionCode;

using execution_contract::PayloadEncoding;

ExecutorOutcome AcousticSectionExecutor::Execute(const ExecutionRequest& request, const PluginExecutionContext& context)
{
    if (request.operation != acoustic_plugin::kSolveSectionOperation ||
        request.inputEncoding != PayloadEncoding::kProtobuf) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "TL 操作或业务 schema 不匹配");
    }
    auto decoded = acoustic::SectionCodec::DecodeTask(request.inputData);
    if (const auto* failure = std::get_if<acoustic::SectionCodecFailure>(&decoded)) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, failure->message);
    }
    auto& task = std::get<acoustic::SectionTaskMessage>(decoded);
    const auto minimumBytes = acoustic::InputContract::ResultBytes(task.input.grid);
    if (!minimumBytes || *minimumBytes > context.maxResultSize) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "结果字节预算不足以容纳所请求的实际网格");
    }
    const auto frequencyHz = task.input.frequency;
    const auto sourceDepthM = task.input.sourceDepth;
    acoustic::SolverControl control;
    control.maxThreads = std::min<std::size_t>(8, context.allowedThreads);
    control.shouldStop = context.stopRequested;
    auto solved = acoustic::TlSolver::Solve(std::move(task.input), control);
    if (const auto* failure = std::get_if<acoustic::SolverFailure>(&solved)) {
        if (failure->code == acoustic::SolverFailureCode::kCanceled) {
            const auto code = std::chrono::steady_clock::now() >= context.deadline ? ExecutionCode::kTimeout
                                                                                   : ExecutionCode::kCancelled;
            return ExecutorOutcome::Failed(code, failure->message);
        }
        if (failure->code == acoustic::SolverFailureCode::kInvalidInput ||
            failure->code == acoustic::SolverFailureCode::kInputCapacityExceeded) {
            return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, failure->message);
        }
        return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, failure->message);
    }
    acoustic::SectionResultMessage result{
        std::move(task.identity),
        {frequencyHz, sourceDepthM, std::get<acoustic::SectionField>(std::move(solved)), std::move(task.preparation)}
    };
    auto encoded = acoustic::SectionCodec::EncodeResult(result);
    if (const auto* failure = std::get_if<acoustic::SectionCodecFailure>(&encoded)) {
        return ExecutorOutcome::Failed(ExecutionCode::kInternal, failure->message);
    }
    auto bytes = std::move(std::get<std::string>(encoded));
    if (bytes.size() > std::min<std::size_t>(context.maxResultSize, acoustic::kMaxSectionResultBytes)) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "编码后的 TL 结果超过本次预算");
    }
    return ExecutorOutcome::Succeeded(std::move(bytes));
}

}  // namespace dcp::plugin

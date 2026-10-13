#include "AcousticExecutor.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <utility>
#include <variant>

#include "acoustic/Acoustic.h"
#include "acoustic_plugin/AcousticPlugin.h"
#include "acoustic_protocol/AcousticProtocol.h"
#include "calculation/ResultAssembler.h"
#include "contracts/PluginContract.h"

namespace dcp::plugin {
using execution_contract::ExecutionCode;
using execution_contract::PayloadEncoding;

AcousticSectionExecutor::AcousticSectionExecutor(std::size_t maxWorkSize)
    : m_maxWorkSize(maxWorkSize)
{
    if (m_maxWorkSize == 0) {
        throw std::invalid_argument("声学叶总工作额度必须为正");
    }
}
ExecutorOutcome AcousticSectionExecutor::Execute(const ExecutionRequest& request, const PluginExecutionContext& context)
{
    if (request.operation != acoustic_plugin::kSolveSectionOperation ||
        request.inputEncoding != PayloadEncoding::kProtobuf) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "TL操作或业务schema不匹配");
    }
    const auto receivedCapacity = request.inputData.capacity() + 1;
    if (receivedCapacity >= m_maxWorkSize) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "收到的声学叶正文capacity超过独立工作额度");
    }
    const acoustic::DecodeOptions decodeOptions{
        acoustic::kMaxSectionMessageBytes, std::min(m_maxWorkSize, acoustic::kMaxSectionDecodePeakBytes),
        receivedCapacity
    };
    auto decoded = acoustic::SectionCodec::DecodeTask(request.inputData, decodeOptions);
    if (const auto* failure = std::get_if<acoustic::SectionCodecFailure>(&decoded)) {
        return ExecutorOutcome::Failed(
            failure->code == acoustic::CodecFailureCode::kCapacity ? ExecutionCode::kUnavailable
                                                                   : ExecutionCode::kInvalidArgument,
            failure->message
        );
    }
    auto task = std::get<acoustic::SectionTask>(std::move(decoded));
    const auto minimumBytes = acoustic::InputContract::ResultBytes(task.input.grid);
    if (!minimumBytes || *minimumBytes > context.maxResultSize) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "结果容量不足以容纳请求的实际网格");
    }
    auto source = acoustic_plugin::MakeSource(task.input);
    acoustic::SolverControl control;
    control.maxThreads = std::min<std::size_t>(8, context.allowedThreads);
    control.shouldStop = context.stopRequested;
    // 数值Reserve已包含decoded物理数组；只扣它看不到的接收正文及仍持有prep/source摘要。
    const auto metadataSize =
        acoustic_plugin::PreparationMemorySize(task.preparation) + acoustic_plugin::SourceMemorySize(source);
    if (metadataSize >= m_maxWorkSize - receivedCapacity) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "声学叶来源摘要与接收正文耗尽工作额度");
    }
    control.maxWorkSize = m_maxWorkSize - receivedCapacity - metadataSize;
    auto solved = acoustic::TlSolver::Solve(std::move(task.input), control);
    if (const auto* failure = std::get_if<acoustic::SolverFailure>(&solved)) {
        if (failure->code == acoustic::SolverFailureCode::kCanceled) {
            const auto code = std::chrono::steady_clock::now() >= context.deadline ? ExecutionCode::kTimeout
                                                                                   : ExecutionCode::kCancelled;
            return ExecutorOutcome::Failed(code, failure->message);
        }
        if (failure->code == acoustic::SolverFailureCode::kInputCapacityExceeded ||
            failure->code == acoustic::SolverFailureCode::kWorkCapacityExceeded) {
            return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, failure->message);
        }
        if (failure->code == acoustic::SolverFailureCode::kInvalidInput) {
            return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, failure->message);
        }
        return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, failure->message);
    }
    auto field = std::get<acoustic::SectionField>(std::move(solved));
    const auto fieldSize = acoustic_plugin::FieldMemorySize(field);
    if (fieldSize > m_maxWorkSize - receivedCapacity - metadataSize) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "声学叶实际场capacity超过独立工作额度");
    }
    acoustic::SectionResult result{
        std::move(task.key), std::move(source), field.effectiveParameters.settings,
        acoustic_plugin::TakeFieldResult(std::move(field)), std::move(task.preparation)
    };
    // 编码尚未分配时先取得真实剩余permit；正文终止符也占用同一总工作额度。
    const auto encodingCapacity = m_maxWorkSize - receivedCapacity - metadataSize - fieldSize;
    if (encodingCapacity <= 1) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "声学叶剩余工作额度不能容纳编码正文");
    }
    const auto publicationMaximum =
        std::min({context.maxResultSize, acoustic::kMaxSectionResultBytes, encodingCapacity - 1});
    auto encoded = acoustic::SectionCodec::EncodeResult(result, publicationMaximum);
    if (const auto* failure = std::get_if<acoustic::SectionCodecFailure>(&encoded)) {
        return ExecutorOutcome::Failed(
            failure->code == acoustic::CodecFailureCode::kCapacity ? ExecutionCode::kUnavailable
                                                                   : ExecutionCode::kExecutionFailed,
            failure->message
        );
    }
    auto bytes = std::get<std::string>(std::move(encoded));
    if (bytes.capacity() + 1 > encodingCapacity) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "声学叶场、摘要与最终编码capacity超过总工作额度");
    }
    return ExecutorOutcome::Succeeded(std::move(bytes));
}
}  // namespace dcp::plugin

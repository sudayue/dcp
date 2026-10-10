
#include "AcousticExecutor.h"

#include <algorithm>
#include <chrono>
#include <utility>
#include <variant>

#include "acoustic/TlSolver.h"
#include "acoustic/codec/CalculationJson.h"
#include "acoustic/codec/SectionCodec.h"
#include "plugins/framework/PluginDefinition.h"

namespace dcp::plugin {
using execution_contract::ExecutionCode;

using execution_contract::ExecutionPayload;
using execution_contract::PayloadEncoding;

ExecutorOutcome AcousticSectionExecutor::Execute(const ExecutionRequest& request, const PluginExecutionContext& context)
{
    const auto& schema = request.input.Schema();
    if (request.operation != acoustic::kSolveSectionOperation || schema.id != acoustic::kSectionTaskSchema ||
        schema.version != acoustic::kSectionProtocolVersion || schema.encoding != PayloadEncoding::kProtobuf) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "TL 操作或业务 schema 不匹配");
    }
    auto decoded = acoustic::SectionCodec::DecodeTask(request.input.InlineData());
    if (const auto* failure = std::get_if<acoustic::SectionCodecFailure>(&decoded)) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, failure->message);
    }
    auto& task = std::get<acoustic::SectionTaskMessage>(decoded);
    const auto minimumBytes = acoustic::InputContract::ResultBytes(task.input.grid);
    if (!minimumBytes || *minimumBytes > context.maxResultBytes) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "结果字节预算不足以容纳所请求的实际网格");
    }
    const auto frequencyHz = task.input.frequencyHz;
    const auto sourceDepthM = task.input.sourceDepthM;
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
    if (bytes.size() > std::min<std::size_t>(context.maxResultBytes, acoustic::kMaxSectionResultBytes)) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "编码后的 TL 结果超过本次预算");
    }
    return ExecutorOutcome::Succeeded(ExecutionPayload{
        std::string(acoustic::kSectionResultSchema), acoustic::kSectionProtocolVersion, PayloadEncoding::kProtobuf,
        std::move(bytes)
    });
}
PluginDefinition AcousticDescriptor(std::string digest)
{
    PluginDefinition descriptor;
    descriptor.release.pluginId = "dcp.acoustic";
    descriptor.metadata.displayName = "内置完整声学";
    descriptor.metadata.source = PluginSource::kBuiltin;
    descriptor.release.version = DCP_ACOUSTIC_PLUGIN_VERSION;
    descriptor.release.packageDigest = std::move(digest);
    descriptor.operations = {
        {std::string(acoustic::kCalculateOperation),
         {std::string(acoustic::kCalculationRequestSchema), 1, PayloadEncoding::kJson},
         {std::string(acoustic::kCalculationResultSchema), 1, PayloadEncoding::kProtobuf},
         PluginOperationKind::kWorkflow,
         PluginOperationVisibility::kPublic},
        {std::string(acoustic::kSolveSectionOperation),
         {std::string(acoustic::kSectionTaskSchema), acoustic::kSectionProtocolVersion, PayloadEncoding::kProtobuf},
         {std::string(acoustic::kSectionResultSchema), acoustic::kSectionProtocolVersion, PayloadEncoding::kProtobuf},
         PluginOperationKind::kCompute,
         PluginOperationVisibility::kInternal}
    };
    descriptor.limits = {
        1, 63, 64 * 1024 * 1024, acoustic::kMaxSectionMessageBytes, acoustic::kMaxCalculationResultBytes
    };
    return descriptor;
}
}  // namespace dcp::plugin

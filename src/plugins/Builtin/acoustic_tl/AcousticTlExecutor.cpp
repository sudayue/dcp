#include "AcousticTlExecutor.h"

#include <algorithm>
#include <chrono>
#include <utility>
#include <variant>

#include "acoustic/Codec/SectionCodec.h"
#include "acoustic/Solver/TlSolver.h"

namespace dcp::plugin {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
using execution_contract::ExecutionPayload;
using execution_contract::PayloadEncoding;

ExecutionOutcome AcousticTlExecutor::Execute(const ExecutionRequest& request, const PluginExecutionContext& context)
{
    if (request.operation != acoustic::kTlOperation || request.input.schemaId != acoustic::kSectionTaskSchema ||
        request.input.schemaVersion != acoustic::kSectionProtocolVersion ||
        request.input.encoding != PayloadEncoding::kProtobuf) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "TL 操作或业务 schema 不匹配");
    }
    auto decoded = acoustic::SectionCodec::DecodeTask(request.input.data);
    if (const auto* failure = std::get_if<acoustic::SectionCodecFailure>(&decoded)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, failure->message);
    }
    const auto& task = std::get<acoustic::SectionTask>(decoded);
    const auto minimumBytes =
        sizeof(double) * (task.grid.rangeCount * task.grid.depthCount + task.grid.rangeCount + task.grid.depthCount);
    if (minimumBytes > context.maxResultBytes) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "结果字节预算不足以容纳所请求的实际网格");
    }
    auto prepared = acoustic::FastAcousticInput::Prepare(task);
    if (const auto* failure = std::get_if<acoustic::SolverFailure>(&prepared)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, failure->message);
    }
    acoustic::SolverControl control;
    control.maxThreads = std::min<std::size_t>(8, context.allowedThreads);
    control.shouldStop = context.stopRequested;
    auto solved = acoustic::TlSolver::Solve(std::move(std::get<acoustic::FastAcousticInput>(prepared)), control);
    if (const auto* failure = std::get_if<acoustic::SolverFailure>(&solved)) {
        if (failure->code == acoustic::SolverFailureCode::kCanceled) {
            const auto code = std::chrono::steady_clock::now() >= context.deadline ? ExecutionCode::kTimeout
                                                                                   : ExecutionCode::kUnavailable;
            return ExecutionOutcome::Failed(code, failure->message);
        }
        if (failure->code == acoustic::SolverFailureCode::kInvalidInput) {
            return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, failure->message);
        }
        return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, failure->message);
    }
    auto encoded = acoustic::SectionCodec::EncodeResult(std::get<acoustic::SectionResult>(solved));
    if (const auto* failure = std::get_if<acoustic::SectionCodecFailure>(&encoded)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, failure->message);
    }
    auto bytes = std::move(std::get<std::string>(encoded));
    if (bytes.size() > context.maxResultBytes) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "编码后的 TL 结果超过本次预算");
    }
    return ExecutionOutcome::Succeeded(ExecutionPayload{std::string(acoustic::kSectionResultSchema),
                                                        acoustic::kSectionProtocolVersion, PayloadEncoding::kProtobuf,
                                                        std::move(bytes)});
}
PluginDescriptor AcousticTlDescriptor(std::string digest)
{
    PluginDescriptor descriptor;
    descriptor.pluginId = "dcp.acoustic_tl";
    descriptor.displayName = "内置声场 TL";
    descriptor.source = PluginSource::kBuiltin;
    descriptor.version = DCP_ACOUSTIC_PLUGIN_VERSION;
    descriptor.packageDigest = std::move(digest);
    descriptor.operations = {
        {std::string(acoustic::kTlOperation),
         {std::string(acoustic::kSectionTaskSchema), acoustic::kSectionProtocolVersion, PayloadEncoding::kProtobuf},
         {std::string(acoustic::kSectionResultSchema), acoustic::kSectionProtocolVersion, PayloadEncoding::kProtobuf}}};
    descriptor.limits = {1, 4, 64 * 1024 * 1024, acoustic::kMaxSectionMessageBytes, 32 * 1024 * 1024};
    return descriptor;
}
}  // namespace dcp::plugin

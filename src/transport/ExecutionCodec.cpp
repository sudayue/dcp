
#include "ExecutionCodec.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

#include "contracts/ValueFormat.h"
#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"

namespace dcp::protocol::v10 {
using dcp::execution_contract::ExecutionFailure;
namespace {

using execution_contract::ExecutionCode;
using execution_contract::PayloadEncoding;

execution::v10::PayloadEncoding ToEncoding(PayloadEncoding encoding) noexcept
{
    switch (encoding) {
        case PayloadEncoding::kUnspecified:
            return execution::v10::PAYLOAD_ENCODING_UNSPECIFIED;
        case PayloadEncoding::kJson:
            return execution::v10::JSON;
        case PayloadEncoding::kProtobuf:
            return execution::v10::PROTOBUF;
        case PayloadEncoding::kBinary:
            return execution::v10::BINARY;
    }
    return execution::v10::PAYLOAD_ENCODING_UNSPECIFIED;
}

std::optional<PayloadEncoding> ReadEncoding(execution::v10::PayloadEncoding encoding) noexcept
{
    switch (encoding) {
        case execution::v10::JSON:
            return PayloadEncoding::kJson;
        case execution::v10::PROTOBUF:
            return PayloadEncoding::kProtobuf;
        case execution::v10::BINARY:
            return PayloadEncoding::kBinary;
        default:
            return std::nullopt;
    }
}

std::string LimitMessage(std::string message)
{
    if (message.size() > kMaxMessageBytes) {
        std::size_t bytes = kMaxMessageBytes;
        // 截断不能留下 UTF-8 多字节字符的前半部分。
        while (bytes > 0 && (static_cast<unsigned char>(message[bytes]) & 0xc0U) == 0x80U) {
            --bytes;
        }
        message.resize(bytes);
    }
    return message;
}

execution::v10::ExecutionError::Code ToCode(ExecutionCode code) noexcept
{
    using Error = execution::v10::ExecutionError;
    switch (code) {
        case ExecutionCode::kInvalidArgument:
            return Error::INVALID_ARGUMENT;
        case ExecutionCode::kNotFound:
            return Error::NOT_FOUND;
        case ExecutionCode::kUnavailable:
            return Error::UNAVAILABLE;
        case ExecutionCode::kExecutionFailed:
            return Error::EXECUTION_FAILED;
        case ExecutionCode::kTimeout:
            return Error::TIMEOUT;
        case ExecutionCode::kTransportFailure:
            return Error::TRANSPORT_FAILURE;
        case ExecutionCode::kInstanceMismatch:
            return Error::INSTANCE_MISMATCH;
        case ExecutionCode::kCancelled:
            return Error::CANCELLED;
        case ExecutionCode::kStopping:
            return Error::STOPPING;
        case ExecutionCode::kNotDispatched:
            return Error::NOT_DISPATCHED;
        case ExecutionCode::kSucceeded:
            return Error::SUCCEEDED;
        case ExecutionCode::kInternal:
            return Error::INTERNAL;
    }
    return Error::INTERNAL;
}

std::optional<ExecutionCode> ReadCode(execution::v10::ExecutionError::Code code) noexcept
{
    using Error = execution::v10::ExecutionError;
    switch (code) {
        case Error::SUCCEEDED:
            return ExecutionCode::kSucceeded;
        case Error::INVALID_ARGUMENT:
            return ExecutionCode::kInvalidArgument;
        case Error::NOT_FOUND:
            return ExecutionCode::kNotFound;
        case Error::UNAVAILABLE:
            return ExecutionCode::kUnavailable;
        case Error::EXECUTION_FAILED:
            return ExecutionCode::kExecutionFailed;
        case Error::TIMEOUT:
            return ExecutionCode::kTimeout;
        case Error::TRANSPORT_FAILURE:
            return ExecutionCode::kTransportFailure;
        case Error::INSTANCE_MISMATCH:
            return ExecutionCode::kInstanceMismatch;
        case Error::INTERNAL:
            return ExecutionCode::kInternal;
        case Error::CANCELLED:
            return ExecutionCode::kCancelled;
        case Error::STOPPING:
            return ExecutionCode::kStopping;
        case Error::NOT_DISPATCHED:
            return ExecutionCode::kNotDispatched;
        default:
            return std::nullopt;
    }
}

bool MatchesTarget(const execution::v10::ExecutionTarget& target, const PluginSelection& selection) noexcept
{
    return target.plugin_id() == selection.release.pluginId && target.exact_version() == selection.release.version &&
           target.package_digest() == selection.release.packageDigest && target.operation() == selection.operation;
}

}  // namespace

execution::v10::PayloadEncoding WritePayloadEncoding(PayloadEncoding encoding)
{
    return ToEncoding(encoding);
}
std::optional<PayloadEncoding> ReadPayloadEncoding(execution::v10::PayloadEncoding input)
{
    return ReadEncoding(input);
}
execution::v10::ExecutionError::Code WriteExecutionCode(ExecutionCode code)
{
    return ToCode(code);
}
std::optional<ExecutionCode> ReadExecutionCode(execution::v10::ExecutionError::Code code)
{
    return ReadCode(code);
}

void WriteExecutionError(const ExecutionFailure& failure, std::string message, execution::v10::ExecutionError* output)
{
    if (failure.code == ExecutionCode::kSucceeded || ReadCode(ToCode(failure.code)) != failure.code) {
        throw std::invalid_argument("错误分支必须使用合法失败码");
    }
    execution::v10::ExecutionError::Fact fact;
    switch (failure.fact) {
        case execution_contract::ExecutionFact::kUnspecified:
            fact = execution::v10::ExecutionError::FACT_UNSPECIFIED;
            break;
        case execution_contract::ExecutionFact::kNotStarted:
            fact = execution::v10::ExecutionError::NOT_STARTED;
            break;
        case execution_contract::ExecutionFact::kMayContinue:
            fact = execution::v10::ExecutionError::MAY_CONTINUE;
            break;
        default:
            throw std::invalid_argument("错误执行事实非法");
    }
    output->Clear();
    output->set_code(ToCode(failure.code));
    output->set_message(LimitMessage(std::move(message)));
    output->set_fact(fact);
    if (failure.externalCode) {
        output->set_external_code(*failure.externalCode);
    }
    output->set_diagnostics(failure.diagnostics.data(), std::min(kMaxDiagnosticBytes, failure.diagnostics.size()));
}

bool ReadExecutionError(const execution::v10::ExecutionError& input, ExecutionFailure& failure, std::string& message)
{
    const auto code = ReadCode(input.code());
    if (!code || *code == ExecutionCode::kSucceeded || input.message().size() > kMaxMessageBytes ||
        input.diagnostics().size() > kMaxDiagnosticBytes ||
        !execution::v10::ExecutionError_Fact_IsValid(input.fact())) {
        return false;
    }
    auto fact = execution_contract::ExecutionFact::kUnspecified;
    if (input.fact() == execution::v10::ExecutionError::MAY_CONTINUE) {
        fact = execution_contract::ExecutionFact::kMayContinue;
    } else if (input.fact() == execution::v10::ExecutionError::NOT_STARTED) {
        fact = execution_contract::ExecutionFact::kNotStarted;
    }
    std::optional<int> externalCode;
    if (input.has_external_code()) {
        externalCode = input.external_code();
    }
    failure = {*code, input.diagnostics(), externalCode, fact};
    message = input.message();
    return true;
}

std::optional<task::v10::TaskDeliveryState> ReadTaskDeliveryResponse(
    const task::v10::QueryTaskDeliveryResponse& input, ExecutionFailure& failure, std::string& message
)
{
    failure = {ExecutionCode::kTransportFailure, {}, {}, execution_contract::ExecutionFact::kMayContinue};
    message = "投递查询响应分支、状态或错误非法";
    if (input.has_state() && task::v10::TaskDeliveryState_IsValid(input.state()) &&
        input.state() != task::v10::DELIVERY_UNSPECIFIED) {
        message.clear();
        return input.state();
    }
    if (input.has_error() && ReadExecutionError(input.error(), failure, message)) {
        // 查询错误不能证明算法未启动，即使远端误带了 NOT_STARTED。
        failure.fact = execution_contract::ExecutionFact::kMayContinue;
    }
    return std::nullopt;
}

void WriteExecutionState(const execution_contract::ExecutionState& state, execution::v10::ExecutionState* output)
{
    output->Clear();
    output->set_task_id(state.taskId);
    switch (state.phase) {
        case execution_contract::ExecutionPhase::kAccepted:
            output->set_phase(execution::v10::ExecutionState::ACCEPTED);
            break;
        case execution_contract::ExecutionPhase::kReturned:
            output->set_phase(execution::v10::ExecutionState::RETURNED);
            break;
        case execution_contract::ExecutionPhase::kDrained:
            output->set_phase(execution::v10::ExecutionState::DRAINED);
            break;
    }
    if (state.terminalCode) {
        output->set_terminal_code(
            *state.terminalCode == ExecutionCode::kSucceeded ? execution::v10::ExecutionError::SUCCEEDED
                                                             : ToCode(*state.terminalCode)
        );
    }
    if (state.stopReason) {
        output->set_stop_reason(ToCode(*state.stopReason));
    }
    if (state.progress) {
        output->set_progress_stage(state.progress->stage);
        output->set_progress_completed(state.progress->completed);
        output->set_progress_total(state.progress->total);
        output->set_progress_revision(state.progress->revision);
    }
}

std::optional<execution_contract::ExecutionState> ReadExecutionState(const execution::v10::ExecutionState& input)
{
    const auto taskId = input.task_id();
    if (!IsValidUuid(taskId) || input.progress_stage().size() > 128 ||
        (input.progress_stage().empty() &&
         (input.progress_completed() != 0 || input.progress_total() != 0 || input.progress_revision() != 0)) ||
        (input.progress_total() != 0 && input.progress_completed() > input.progress_total()) ||
        input.progress_completed() > std::numeric_limits<std::size_t>::max() ||
        input.progress_total() > std::numeric_limits<std::size_t>::max()) {
        return std::nullopt;
    }
    execution_contract::ExecutionState state{taskId, execution_contract::ExecutionPhase::kAccepted, {}, {}, {}};
    switch (input.phase()) {
        case execution::v10::ExecutionState::ACCEPTED:
            break;
        case execution::v10::ExecutionState::RETURNED:
            state.phase = execution_contract::ExecutionPhase::kReturned;
            break;
        case execution::v10::ExecutionState::DRAINED:
            state.phase = execution_contract::ExecutionPhase::kDrained;
            break;
        default:
            return std::nullopt;
    }
    if (input.has_terminal_code()) {
        if (input.terminal_code() == execution::v10::ExecutionError::SUCCEEDED) {
            state.terminalCode = ExecutionCode::kSucceeded;
        } else {
            state.terminalCode = ReadCode(input.terminal_code());
            if (!state.terminalCode) {
                return std::nullopt;
            }
        }
    }
    if (input.has_stop_reason()) {
        state.stopReason = ReadCode(input.stop_reason());
        if (!state.stopReason ||
            (*state.stopReason != ExecutionCode::kCancelled && *state.stopReason != ExecutionCode::kTimeout &&
             *state.stopReason != ExecutionCode::kStopping)) {
            return std::nullopt;
        }
    }
    if (!input.progress_stage().empty()) {
        state.progress = execution_contract::ExecutionProgress{
            input.progress_stage(), static_cast<std::size_t>(input.progress_completed()),
            static_cast<std::size_t>(input.progress_total()), input.progress_revision()
        };
    }
    return state;
}

std::optional<execution_contract::ExecutionState> ReadExecutionStateResponse(
    const execution::v10::ExecutionStateResponse& input, std::string_view taskId, std::string& error
)
{
    error.clear();
    if (input.has_state()) {
        auto state = ReadExecutionState(input.state());
        if (state && state->taskId == taskId) {
            return state;
        }
        error = "执行状态查询响应的任务关联或状态非法";
    } else if (input.has_unknown() && input.unknown()) {
        return std::nullopt;
    } else if (input.has_error()) {
        ExecutionFailure failure;
        std::string message;
        if (ReadExecutionError(input.error(), failure, message)) {
            error = "执行状态查询被拒绝，code=" + execution::v10::ExecutionError_Code_Name(input.error().code()) +
                    "：" + message;
        } else {
            error = "执行状态查询错误分支非法";
        }
    } else {
        error = "执行状态查询缺少有效响应分支";
    }
    return std::nullopt;
}

void WritePublication(const PluginDefinition& publication, common::v10::PluginPublication* output)
{
    const auto& release = publication.release;

    const auto& operations = publication.operations;
    const auto& capacity = publication.limits;

    output->Clear();
    output->set_plugin_id(release.pluginId);
    output->set_display_name(publication.displayName);
    output->set_version(release.version);
    output->set_package_digest(release.packageDigest);
    for (const auto& operation : operations) {
        auto* encoded = output->add_operations();
        encoded->set_name(operation.name);
        encoded->set_input_encoding(ToEncoding(operation.inputEncoding));
        encoded->set_output_encoding(ToEncoding(operation.outputEncoding));
        encoded->set_kind(
            operation.kind == PluginOperationKind::kWorkflow ? common::v10::PluginOperation::WORKFLOW
                                                             : common::v10::PluginOperation::COMPUTE
        );
        encoded->set_visibility(
            operation.visibility == PluginOperationVisibility::kInternal ? common::v10::PluginOperation::INTERNAL
                                                                         : common::v10::PluginOperation::PUBLIC
        );
    }
    auto* limits = output->mutable_limits();
    limits->set_max_running(capacity.maxRunning);
    limits->set_max_queued(capacity.maxQueued);
    limits->set_max_queued_size(capacity.maxQueuedSize);
    limits->set_max_input_size(capacity.maxInputSize);
    limits->set_max_result_size(capacity.maxResultSize);
}

std::optional<PluginDefinition> ReadPublication(const common::v10::PluginPublication& input, std::string& error)
{
    error.clear();
    if (!input.has_limits() || input.operations_size() > 64 ||
        input.limits().max_queued_size() > std::numeric_limits<std::size_t>::max() ||
        input.limits().max_input_size() > std::numeric_limits<std::size_t>::max() ||
        input.limits().max_result_size() > std::numeric_limits<std::size_t>::max()) {
        error = "插件描述缺少容量或容量超出本平台范围";
        return std::nullopt;
    }
    PluginDefinition descriptor;
    descriptor.release.pluginId = input.plugin_id();
    descriptor.displayName = input.display_name();
    descriptor.release.version = input.version();
    descriptor.release.packageDigest = input.package_digest();
    descriptor.limits = {
        input.limits().max_running(), input.limits().max_queued(),
        static_cast<std::size_t>(input.limits().max_queued_size()),
        static_cast<std::size_t>(input.limits().max_input_size()),
        static_cast<std::size_t>(input.limits().max_result_size())
    };
    descriptor.operations.reserve(static_cast<std::size_t>(input.operations_size()));
    for (const auto& operation : input.operations()) {
        const auto inputEncoding = ReadEncoding(operation.input_encoding());
        const auto outputEncoding = ReadEncoding(operation.output_encoding());
        if (!inputEncoding || !outputEncoding) {
            error = "插件操作的输入输出 schema 或编码非法";
            return std::nullopt;
        }
        PluginOperation decoded{operation.name(), *inputEncoding, *outputEncoding};
        if (operation.kind() == common::v10::PluginOperation::WORKFLOW) {
            decoded.kind = PluginOperationKind::kWorkflow;
        } else if (operation.kind() != common::v10::PluginOperation::COMPUTE) {
            error = "插件操作执行类别未知";
            return std::nullopt;
        }
        if (operation.visibility() == common::v10::PluginOperation::INTERNAL) {
            decoded.visibility = PluginOperationVisibility::kInternal;
        } else if (operation.visibility() != common::v10::PluginOperation::PUBLIC) {
            error = "插件操作可见性未知";
            return std::nullopt;
        }
        descriptor.operations.push_back(std::move(decoded));
    }
    if (const auto validation = descriptor.Validate()) {
        error = *validation;
        return std::nullopt;
    }
    return descriptor;
}

void WriteAdvertisement(const PluginAdvertisement& advertisement, common::v10::PluginAdvertisement* output)
{
    output->Clear();
    WritePublication(advertisement.definition, output->mutable_definition());
    const auto& operations = advertisement.capabilities.enabledOperations;
    const auto maxLiveSessions = advertisement.capabilities.maxLiveSessions;

    output->set_max_live_sessions(maxLiveSessions);
    for (const auto& capability : operations) {
        auto* encoded = output->add_enabled_operations();
        encoded->set_operation(capability.operation);
        encoded->set_max_input_size(capability.maxInputSize);
        encoded->set_max_result_size(capability.maxResultSize);
    }
}
void WriteInstanceAdvertisement(
    const PluginInstanceAdvertisement& instance, common::v10::PluginInstanceAdvertisement* output
)
{
    output->Clear();
    output->set_instance_id(instance.instanceId);
    output->set_endpoint(instance.rpcEndpoint);
    output->set_instance_name(instance.instanceName);
    WriteAdvertisement(instance.advertisement, output->mutable_plugin());
}

std::optional<PluginInstanceAdvertisement> ReadInstanceAdvertisement(
    const common::v10::PluginInstanceAdvertisement& input, std::string& error
)
{
    auto advertisement = ReadAdvertisement(input.plugin(), error);
    if (!advertisement) {
        return std::nullopt;
    }
    if (!IsValidUuid(input.instance_id()) || !net::IsValidAdvertisedEndpoint(input.endpoint()) ||
        input.instance_name().empty() || input.instance_name().size() > 128 ||
        std::any_of(input.instance_name().begin(), input.instance_name().end(), [](unsigned char value) {
            return value < 32 || value == 127;
        })) {
        error = "插件实例广告的身份、端点或展示名称无效";
        return std::nullopt;
    }
    return PluginInstanceAdvertisement{
        input.instance_id(), input.endpoint(), input.instance_name(), std::move(*advertisement)
    };
}

std::optional<PluginAdvertisement> ReadAdvertisement(const common::v10::PluginAdvertisement& input, std::string& error)
{
    if (!input.has_definition() || input.enabled_operations_size() > 64) {
        error = "实例广告缺少发布定义或启用操作过多";
        return std::nullopt;
    }
    auto definition = ReadPublication(input.definition(), error);
    if (!definition) {
        return std::nullopt;
    }
    PluginAdvertisement advertisement;
    advertisement.definition = std::move(*definition);
    advertisement.capabilities.maxLiveSessions = input.max_live_sessions();
    for (const auto& capability : input.enabled_operations()) {
        if (capability.max_input_size() > std::numeric_limits<std::size_t>::max() ||
            capability.max_result_size() > std::numeric_limits<std::size_t>::max()) {
            error = "实例操作容量超出本平台范围";
            return std::nullopt;
        }
        advertisement.capabilities.enabledOperations.push_back(
            {capability.operation(), static_cast<std::size_t>(capability.max_input_size()),
             static_cast<std::size_t>(capability.max_result_size())}
        );
    }
    if (const auto validation = advertisement.Validate()) {
        error = *validation;
        return std::nullopt;
    }
    return advertisement;
}

namespace {
void WriteBinding(const execution_contract::ExecutionBinding& binding, execution::v10::ExecutionBinding* output)
{
    output->set_task_id(binding.taskId);
    output->set_root_task_id(binding.rootTaskId);
    output->set_control_instance_id(binding.controlInstanceId);
    output->set_node_instance_id(binding.nodeInstanceId);
    output->set_plugin_instance_id(binding.pluginInstanceId);
}
std::optional<execution_contract::ExecutionBinding> ReadBinding(const execution::v10::ExecutionBinding& input)
{
    if (!IsValidUuid(input.task_id()) || !IsValidUuid(input.root_task_id()) ||
        !IsValidUuid(input.control_instance_id()) || !IsValidUuid(input.node_instance_id()) ||
        !IsValidUuid(input.plugin_instance_id())) {
        return std::nullopt;
    }
    return execution_contract::ExecutionBinding{
        input.task_id(), input.root_task_id(), input.control_instance_id(), input.node_instance_id(),
        input.plugin_instance_id()
    };
}
}  // namespace

namespace {
void WriteCallHeader(const execution_contract::CallMetadata& call, task::v10::CallHeader* output)
{
    output->Clear();
    const auto& release = call.selection.release;
    auto* target = output->mutable_target();
    target->set_plugin_id(release.pluginId);
    target->set_exact_version(release.version);
    target->set_package_digest(release.packageDigest);
    target->set_operation(call.selection.operation);
    output->set_input_encoding(ToEncoding(call.inputEncoding));
    output->set_request_id(call.requestId);
    output->set_input_size(call.inputSize);
    output->set_remaining_timeout(call.remainingTimeout);
    output->set_max_result_size(call.maxResultSize);
}
std::optional<execution_contract::CallMetadata> ReadCallHeader(
    const task::v10::CallHeader& input, std::size_t maxSize, std::string& error, bool selecting = false
)
{
    auto schema = ReadPayloadEncoding(input.input_encoding());
    PluginRelease release{input.target().plugin_id(), input.target().exact_version(), input.target().package_digest()};
    const bool logicalTarget =
        selecting && IsValidIdentifier(release.pluginId) && release.version.empty() && release.packageDigest.empty();
    const bool pendingEncoding = selecting && input.input_encoding() == execution::v10::PAYLOAD_ENCODING_UNSPECIFIED;
    if ((!schema && !pendingEncoding) || (!logicalTarget && ValidatePluginRelease(release)) ||
        !IsValidIdentifier(input.target().operation()) || !IsValidRequestId(input.request_id()) ||
        input.input_size() > maxSize || input.max_result_size() == 0 ||
        input.max_result_size() > std::numeric_limits<std::size_t>::max() || input.remaining_timeout() == 0 ||
        input.remaining_timeout() > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
        error = "流调用的合同、关联、长度或预算非法";
        return std::nullopt;
    }
    return execution_contract::CallMetadata{
        {std::move(release), input.target().operation()},  input.request_id(),
        static_cast<std::size_t>(input.input_size()),      input.remaining_timeout(),
        static_cast<std::size_t>(input.max_result_size()), schema.value_or(PayloadEncoding::kUnspecified)
    };
}
}  // namespace
void WriteStreamAuthorization(
    const execution_contract::ExecutionAuthorization& authorization, std::string_view receiver,
    task::v10::BoundTaskHeader* output
)
{
    if (!IsValidUuid(receiver)) {
        throw std::invalid_argument("绑定接收实例无效");
    }
    output->Clear();
    WriteCallHeader(
        {authorization.selection, authorization.requestId, authorization.inputSize, authorization.remainingTimeout,
         authorization.maxResultSize, authorization.inputEncoding},
        output->mutable_call()
    );
    WriteBinding(authorization.binding, output->mutable_binding());
}
std::optional<execution_contract::ExecutionAuthorization> ReadStreamAuthorization(
    const task::v10::BoundTaskHeader& input, std::size_t maxSize, std::string& error
)
{
    auto call = ReadCallHeader(input.call(), maxSize, error);
    auto binding = ReadBinding(input.binding());
    if (!call || !binding) {
        if (error.empty()) {
            error = "流调用缺少完整执行绑定或本跳身份";
        }
        return std::nullopt;
    }
    return execution_contract::ExecutionAuthorization{
        std::move(call->selection),
        std::move(*binding),
        std::move(call->requestId),
        call->remainingTimeout,
        call->maxResultSize,
        call->inputSize,
        std::string{},
        call->inputEncoding
    };
}
void WriteChildMetadata(
    const execution_contract::ChildCallMetadata& metadata, std::string_view receiver,
    workflow::v10::ChildTaskHeader* output
)
{
    output->Clear();
    output->set_plugin_id(metadata.call.selection.release.pluginId);
    output->set_operation(metadata.call.selection.operation);
    output->set_request_id(metadata.call.requestId);
    output->set_input_size(metadata.call.inputSize);
    output->set_remaining_timeout(metadata.call.remainingTimeout);
    output->set_max_result_size(metadata.call.maxResultSize);
    output->set_caller_task_id(metadata.callerTaskId);
    output->set_caller_node_instance_id(metadata.expectedNodeInstanceId);
    output->set_requester_instance_id(metadata.requesterInstanceId);
    output->set_caller_plugin_instance_id(metadata.callerPluginInstanceId);
    output->set_expected_instance_id(std::string(receiver));
}
std::optional<execution_contract::ChildCallMetadata> ReadChildMetadata(
    const workflow::v10::ChildTaskHeader& input, std::size_t maxSize, std::string& error
)
{
    if (!IsValidIdentifier(input.plugin_id()) || !IsValidIdentifier(input.operation()) ||
        !IsValidRequestId(input.request_id()) || !IsValidUuid(input.caller_task_id()) ||
        !IsValidUuid(input.caller_node_instance_id()) || !IsValidUuid(input.requester_instance_id()) ||
        !IsValidUuid(input.caller_plugin_instance_id()) || !IsValidUuid(input.expected_instance_id()) ||
        input.input_size() > maxSize || input.max_result_size() == 0 ||
        input.max_result_size() > std::numeric_limits<std::size_t>::max() || input.remaining_timeout() == 0 ||
        input.remaining_timeout() > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
        error = "子调用缺少合法操作、父来源、关联或预算";
        return std::nullopt;
    }
    return execution_contract::ChildCallMetadata{
        {{PluginRelease{input.plugin_id(), {}, {}}, input.operation()},
         input.request_id(),
         static_cast<std::size_t>(input.input_size()),
         input.remaining_timeout(),
         static_cast<std::size_t>(input.max_result_size()),
         PayloadEncoding::kUnspecified},
        input.caller_task_id(),
        input.caller_node_instance_id(),
        input.requester_instance_id(),
        input.caller_plugin_instance_id(),
        {}
    };
}

void WriteTaskReport(
    std::string_view requestId, const PluginSelection& selected, const PayloadEncoding& outputEncoding,
    std::string_view localPluginInstanceId, const TaskReport& report, task::v10::DeliveryOutcome* output
)
{
    output->Clear();

    output->set_request_id(std::string(requestId));
    if (const auto* success = std::get_if<TaskDelivered>(&report.value)) {
        if (ValidatePayloadEncoding(success->encoding) ||
            execution_contract::ValidateExecutionReceipt(success->receipt) || success->encoding != outputEncoding ||
            success->receipt.target != selected.release || success->receipt.operation != selected.operation ||
            (!localPluginInstanceId.empty() && success->receipt.pluginInstanceId != localPluginInstanceId)) {
            throw std::invalid_argument("交付报告必须具有冻结的输出合同和实际回执");
        }
        auto* delivered = output->mutable_delivered();
        auto* target = delivered->mutable_target();
        target->set_plugin_id(success->receipt.target.pluginId);
        target->set_exact_version(success->receipt.target.version);
        target->set_package_digest(success->receipt.target.packageDigest);
        target->set_operation(success->receipt.operation);
        delivered->set_encoding(ToEncoding(success->encoding));
        delivered->set_length(success->size);
        delivered->set_plugin_instance_id(success->receipt.pluginInstanceId);
        delivered->set_message(LimitMessage(report.message));
        return;
    }
    WriteExecutionError(std::get<ExecutionFailure>(report.value), report.message, output->mutable_error());
}

TaskReport ReadTaskReport(
    const task::v10::DeliveryOutcome& input, std::string_view requestId, const PluginSelection& selected,
    const PayloadEncoding& outputEncoding, std::size_t maxResultSize, TaskReportReadStatus* status
)
{
    if (status) {
        *status = TaskReportReadStatus::kInvalid;
    }
    const auto invalid = [](std::string message) {
        return TaskReport{
            ExecutionFailure{
                ExecutionCode::kInstanceMismatch, {}, std::nullopt, execution_contract::ExecutionFact::kMayContinue
            },
            std::move(message)
        };
    };
    if (input.request_id() != requestId) {
        return invalid("交付报告的版本或调用关联不一致");
    }
    if (input.has_error()) {
        ExecutionFailure failure;
        std::string message;
        if (!ReadExecutionError(input.error(), failure, message)) {
            return invalid("交付报告的错误码、执行事实或诊断长度非法");
        }
        if (status) {
            *status = TaskReportReadStatus::kValid;
        }
        return {std::move(failure), std::move(message)};
    }
    if (!input.has_delivered()) {
        return invalid("交付报告缺少明确结果分支");
    }
    const auto& delivered = input.delivered();
    const auto schema = ReadPayloadEncoding(delivered.encoding());
    if (!schema || *schema != outputEncoding || !MatchesTarget(delivered.target(), selected) ||
        !IsValidUuid(delivered.plugin_instance_id()) || delivered.length() > maxResultSize ||
        delivered.message().size() > kMaxMessageBytes) {
        return invalid("交付报告的输出、实际实例、长度或预算不匹配");
    }
    if (status) {
        *status = TaskReportReadStatus::kValid;
    }
    return {
        TaskDelivered{
            *schema,
            static_cast<std::size_t>(delivered.length()),
            {selected.release, selected.operation, delivered.plugin_instance_id()}
        },
        delivered.message()
    };
}

}  // namespace dcp::protocol::v10

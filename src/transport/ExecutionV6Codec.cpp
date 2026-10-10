
#include "ExecutionV6Codec.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

#include "contracts/ValueFormat.h"
#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"

namespace dcp::protocol::v6 {
using dcp::execution_contract::ExecutionFailure;
using dcp::execution_contract::ExecutionSuccess;
namespace {

using execution_contract::BoundExecution;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
using execution_contract::ExecutionPayload;
using execution_contract::ExecutionReceipt;
using execution_contract::PayloadEncoding;

common::v6::PayloadEncoding ToEncoding(PayloadEncoding encoding) noexcept
{
    switch (encoding) {
        case PayloadEncoding::kJson:
            return common::v6::JSON;
        case PayloadEncoding::kProtobuf:
            return common::v6::PROTOBUF;
    }
    return common::v6::PAYLOAD_ENCODING_UNSPECIFIED;
}

std::optional<PayloadEncoding> ReadEncoding(common::v6::PayloadEncoding encoding) noexcept
{
    switch (encoding) {
        case common::v6::JSON:
            return PayloadEncoding::kJson;
        case common::v6::PROTOBUF:
            return PayloadEncoding::kProtobuf;
        default:
            return std::nullopt;
    }
}

std::optional<PayloadSchema> ReadSchema(
    std::string_view id, std::uint32_t version, common::v6::PayloadEncoding encoding
)
{
    const auto decoded = ReadEncoding(encoding);
    if (!IsValidPluginId(id) || version == 0 || !decoded) {
        return std::nullopt;
    }
    return PayloadSchema{std::string(id), version, *decoded};
}

void WriteSchema(const PayloadSchema& schema, common::v6::PayloadSchema* output)
{
    output->set_id(schema.id);
    output->set_version(schema.version);
    output->set_encoding(ToEncoding(schema.encoding));
}

bool IsValidRequestId(std::string_view id) noexcept
{
    return !id.empty() && id.size() <= 128 &&
           std::all_of(id.begin(), id.end(), [](unsigned char character) { return character > 32 && character < 127; });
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

execution::v6::ExecutionError::Code ToCode(ExecutionCode code) noexcept
{
    using Error = execution::v6::ExecutionError;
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
        case ExecutionCode::kInternal:
            return Error::INTERNAL;
    }
    return Error::INTERNAL;
}

std::optional<ExecutionCode> ReadCode(execution::v6::ExecutionError::Code code) noexcept
{
    using Error = execution::v6::ExecutionError;
    switch (code) {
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

bool MatchesTarget(const execution::v6::ExecutionTarget& target, const PluginSelection& selection) noexcept
{
    return target.plugin_id() == selection.release.pluginId && target.exact_version() == selection.release.version &&
           target.package_digest() == selection.release.packageDigest && target.operation() == selection.operation;
}

ExecutionOutcome InvalidResponse(std::string message)
{
    return ExecutionOutcome::Failed(ExecutionCode::kInternal, std::move(message), {}, std::nullopt, true);
}

}  // namespace

void WritePayloadSchema(const PayloadSchema& schema, common::v6::PayloadSchema* output)
{
    WriteSchema(schema, output);
}
std::optional<PayloadSchema> ReadPayloadSchema(const common::v6::PayloadSchema& input)
{
    return ReadSchema(input.id(), input.version(), input.encoding());
}
void WriteDataReference(const data::DataReference& reference, execution::v6::DataReference* output)
{
    output->set_node_instance_id(reference.nodeInstanceId);
    output->set_producer_instance_id(reference.producerInstanceId);
    output->set_object_id(reference.objectId);
    output->set_schema_id(reference.schema.id);
    output->set_schema_version(reference.schema.version);
    output->set_encoding(ToEncoding(reference.schema.encoding));
    output->set_length(reference.length);
    output->set_sha256(reference.sha256);
}
std::optional<data::DataReference> ReadDataReference(const execution::v6::DataReference& input)
{
    const auto encoding = ReadEncoding(input.encoding());
    if (!encoding) {
        return std::nullopt;
    }
    data::DataReference reference{input.node_instance_id(), input.producer_instance_id(),
                                  input.object_id(),        {input.schema_id(), input.schema_version(), *encoding},
                                  input.length(),           input.sha256()};
    if (data::ValidateReference(reference)) {
        return std::nullopt;
    }
    return reference;
}
void WritePayload(ExecutionPayload payload, execution::v6::ExecutionPayload* output)
{
    output->Clear();
    if (const auto* reference = payload.Reference()) {
        auto* body = output->mutable_referenced_payload();
        WriteDataReference(*reference, body->mutable_reference());
        if (const auto* token = payload.ConsumptionToken()) {
            body->set_consumption_token(*token);
        }
    } else {
        auto* body = output->mutable_inline_payload();
        WriteSchema(payload.Schema(), body->mutable_schema());
        body->set_data(std::move(payload).TakeInlineData());
    }
}
std::optional<ExecutionPayload> ReadPayload(
    const execution::v6::ExecutionPayload& input, std::size_t maxBytes, std::string& error
)
{
    if (input.has_inline_payload()) {
        const auto& body = input.inline_payload();
        const auto& wireSchema = body.schema();
        auto schema = ReadSchema(wireSchema.id(), wireSchema.version(), wireSchema.encoding());
        if (!schema || body.data().size() > std::min(maxBytes, data::kInlineBytes)) {
            error = "inline 数据合同无效、超过 64KiB 或真实字节预算";
            return std::nullopt;
        }
        return ExecutionPayload{std::move(*schema), body.data()};
    }
    if (input.has_referenced_payload()) {
        const auto& body = input.referenced_payload();
        auto reference = ReadDataReference(body.reference());
        if (!reference || reference->length > maxBytes) {
            error = "DataRef 无效或真实长度超过预算";
            return std::nullopt;
        }
        if (body.has_consumption_token()) {
            if (!IsCanonicalSha256(body.consumption_token())) {
                error = "数据消费凭证格式非法";
                return std::nullopt;
            }
            return ExecutionPayload(data::DataConsumption{std::move(*reference), body.consumption_token()});
        }
        return ExecutionPayload(std::move(*reference));
    }
    error = "载荷缺少互斥 inline/DataRef 内容";
    return std::nullopt;
}

execution::v6::ExecutionError::Code WriteExecutionCode(ExecutionCode code)
{
    return ToCode(code);
}
std::optional<ExecutionCode> ReadExecutionCode(execution::v6::ExecutionError::Code code)
{
    return ReadCode(code);
}

void WriteExecutionState(const execution_contract::ExecutionState& state, execution::v6::ExecutionState* output)
{
    output->Clear();
    output->set_task_id(state.taskId);
    switch (state.phase) {
        case execution_contract::ExecutionPhase::kAccepted:
            output->set_phase(execution::v6::ExecutionState::ACCEPTED);
            break;
        case execution_contract::ExecutionPhase::kReturned:
            output->set_phase(execution::v6::ExecutionState::RETURNED);
            break;
        case execution_contract::ExecutionPhase::kDrained:
            output->set_phase(execution::v6::ExecutionState::DRAINED);
            break;
    }
    if (state.terminalCode) {
        output->set_terminal_code(
            *state.terminalCode == ExecutionCode::kSucceeded ? execution::v6::ExecutionError::CODE_UNSPECIFIED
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

std::optional<execution_contract::ExecutionState> ReadExecutionState(const execution::v6::ExecutionState& input)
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
        case execution::v6::ExecutionState::ACCEPTED:
            break;
        case execution::v6::ExecutionState::RETURNED:
            state.phase = execution_contract::ExecutionPhase::kReturned;
            break;
        case execution::v6::ExecutionState::DRAINED:
            state.phase = execution_contract::ExecutionPhase::kDrained;
            break;
        default:
            return std::nullopt;
    }
    if (input.has_terminal_code()) {
        if (input.terminal_code() == execution::v6::ExecutionError::CODE_UNSPECIFIED) {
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

void WritePublicationFields(
    const PluginRelease& release, const PluginMetadata& metadata, const std::vector<PluginOperation>& operations,
    const PluginCapacity& capacity, common::v6::PluginPublication* output
)
{
    output->Clear();
    output->set_plugin_id(release.pluginId);
    output->set_display_name(metadata.displayName);
    output->set_source(
        metadata.source == PluginSource::kBuiltin ? common::v6::PluginPublication::BUILTIN
                                                  : common::v6::PluginPublication::EXTERNAL
    );
    output->set_adapter(metadata.adapter);
    output->set_version(release.version);
    output->set_package_digest(release.packageDigest);
    for (const auto& operation : operations) {
        auto* encoded = output->add_operations();
        encoded->set_name(operation.name);
        WriteSchema(operation.input, encoded->mutable_input());
        WriteSchema(operation.output, encoded->mutable_output());
        encoded->set_kind(
            operation.kind == PluginOperationKind::kWorkflow ? common::v6::PluginOperation::WORKFLOW
                                                             : common::v6::PluginOperation::COMPUTE
        );
        encoded->set_visibility(
            operation.visibility == PluginOperationVisibility::kInternal ? common::v6::PluginOperation::INTERNAL
                                                                         : common::v6::PluginOperation::PUBLIC
        );
    }
    auto* limits = output->mutable_limits();
    limits->set_max_running(capacity.maxRunning);
    limits->set_max_queued(capacity.maxQueued);
    limits->set_max_queued_bytes(capacity.maxQueuedBytes);
    limits->set_max_input_bytes(capacity.maxInputBytes);
    limits->set_max_result_bytes(capacity.maxResultBytes);
}

std::optional<PluginWirePublication> ReadPublication(const common::v6::PluginPublication& input, std::string& error)
{
    error.clear();
    if (!input.has_limits() || input.operations_size() > 64 ||
        input.limits().max_queued_bytes() > std::numeric_limits<std::size_t>::max() ||
        input.limits().max_input_bytes() > std::numeric_limits<std::size_t>::max() ||
        input.limits().max_result_bytes() > std::numeric_limits<std::size_t>::max()) {
        error = "插件描述缺少容量或容量超出本平台范围";
        return std::nullopt;
    }
    PluginWirePublication descriptor;
    if (input.source() == common::v6::PluginPublication::BUILTIN) {
        descriptor.metadata.source = PluginSource::kBuiltin;
    } else if (input.source() == common::v6::PluginPublication::EXTERNAL) {
        descriptor.metadata.source = PluginSource::kExternal;
    } else {
        error = "插件来源枚举未知";
        return std::nullopt;
    }
    descriptor.release.pluginId = input.plugin_id();
    descriptor.metadata.displayName = input.display_name();
    descriptor.metadata.adapter = input.adapter();
    descriptor.release.version = input.version();
    descriptor.release.packageDigest = input.package_digest();
    descriptor.limits = {
        input.limits().max_running(), input.limits().max_queued(),
        static_cast<std::size_t>(input.limits().max_queued_bytes()),
        static_cast<std::size_t>(input.limits().max_input_bytes()),
        static_cast<std::size_t>(input.limits().max_result_bytes())
    };
    descriptor.operations.reserve(static_cast<std::size_t>(input.operations_size()));
    for (const auto& operation : input.operations()) {
        const auto inputSchema =
            ReadSchema(operation.input().id(), operation.input().version(), operation.input().encoding());
        const auto outputSchema =
            ReadSchema(operation.output().id(), operation.output().version(), operation.output().encoding());
        if (!inputSchema || !outputSchema) {
            error = "插件操作的输入输出 schema 或编码非法";
            return std::nullopt;
        }
        PluginOperation decoded{operation.name(), *inputSchema, *outputSchema};
        if (operation.kind() == common::v6::PluginOperation::WORKFLOW) {
            decoded.kind = PluginOperationKind::kWorkflow;
        } else if (operation.kind() != common::v6::PluginOperation::COMPUTE) {
            error = "插件操作执行类别未知";
            return std::nullopt;
        }
        if (operation.visibility() == common::v6::PluginOperation::INTERNAL) {
            decoded.visibility = PluginOperationVisibility::kInternal;
        } else if (operation.visibility() != common::v6::PluginOperation::PUBLIC) {
            error = "插件操作可见性未知";
            return std::nullopt;
        }
        descriptor.operations.push_back(std::move(decoded));
    }
    if (const auto validation = ValidatePluginRelease(descriptor.release)) {
        error = *validation;
        return std::nullopt;
    }
    if (descriptor.metadata.displayName.empty() || descriptor.metadata.displayName.size() > 512 ||
        descriptor.metadata.adapter.size() > 128 || descriptor.operations.empty()) {
        error = "插件发布的元数据或操作集合字段无效";
        return std::nullopt;
    }
    return descriptor;
}

void WriteAdvertisementFields(
    const std::vector<PluginOperationCapability>& operations, std::size_t maxLiveSessions,
    common::v6::PluginAdvertisement* output
)
{
    output->set_max_live_sessions(maxLiveSessions);
    for (const auto& capability : operations) {
        auto* encoded = output->add_enabled_operations();
        encoded->set_operation(capability.operation);
        encoded->set_max_input_bytes(capability.maxInputBytes);
        encoded->set_max_result_bytes(capability.maxResultBytes);
    }
}
std::optional<PluginWireInstance> ReadInstanceAdvertisement(
    const common::v6::PluginInstanceAdvertisement& input, std::string& error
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
        error = "节点报告的插件实例身份、端点或展示名称无效";
        return std::nullopt;
    }
    return PluginWireInstance{input.instance_id(), input.endpoint(), input.instance_name(), std::move(*advertisement)};
}

std::optional<PluginWireAdvertisement> ReadAdvertisement(
    const common::v6::PluginAdvertisement& input, std::string& error
)
{
    if (!input.has_definition() || input.enabled_operations_size() > 64) {
        error = "实例广告缺少发布定义或启用操作过多";
        return std::nullopt;
    }
    auto definition = ReadPublication(input.definition(), error);
    if (!definition) {
        return std::nullopt;
    }
    PluginWireAdvertisement advertisement;
    advertisement.definition = std::move(*definition);
    advertisement.maxLiveSessions = input.max_live_sessions();
    for (const auto& capability : input.enabled_operations()) {
        if (capability.max_input_bytes() > std::numeric_limits<std::size_t>::max() ||
            capability.max_result_bytes() > std::numeric_limits<std::size_t>::max()) {
            error = "实例操作容量超出本平台范围";
            return std::nullopt;
        }
        advertisement.enabledOperations.push_back(
            {capability.operation(), static_cast<std::size_t>(capability.max_input_bytes()),
             static_cast<std::size_t>(capability.max_result_bytes())}
        );
    }
    if (advertisement.maxLiveSessions == 0 || advertisement.enabledOperations.empty()) {
        error = "实例能力缺少逻辑会话容量或启用操作";
        return std::nullopt;
    }
    return advertisement;
}

namespace {
void WriteBinding(const execution_contract::ExecutionBinding& binding, execution::v6::ExecutionBinding* output)
{
    output->set_task_id(binding.taskId);
    output->set_root_task_id(binding.rootTaskId);
    output->set_control_instance_id(binding.controlInstanceId);
    output->set_node_instance_id(binding.nodeInstanceId);
    output->set_plugin_instance_id(binding.pluginInstanceId);
}
std::optional<execution_contract::ExecutionBinding> ReadBinding(const execution::v6::ExecutionBinding& input)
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
template <typename TInvocation, typename RpcOutput>
void WriteCallFields(TInvocation invocation, std::string_view receiver, RpcOutput* output)
{
    output->set_protocol_version(kExecutionProtocolVersion);
    output->set_request_id(std::move(invocation.request.requestId));
    output->set_expected_instance_id(std::string(receiver));
    auto* target = output->mutable_target();
    target->set_plugin_id(std::move(invocation.target.pluginId));
    target->set_exact_version(std::move(invocation.target.version));
    target->set_package_digest(std::move(invocation.target.packageDigest));
    target->set_operation(std::move(invocation.request.operation));
    output->set_remaining_timeout_ms(invocation.remainingTimeoutMs);
    output->set_max_result_bytes(invocation.maxResultBytes);
    WritePayload(std::move(invocation.request.input), output->mutable_input());
}
template <typename TInvocation, typename RpcInput>
std::optional<TInvocation> ReadCallFields(const RpcInput& input, std::size_t maxInputBytes, std::string& error)
{
    const auto& target = input.target();
    if (input.protocol_version() != kExecutionProtocolVersion || !IsValidUuid(input.expected_instance_id()) ||
        !IsValidRequestId(input.request_id()) || !IsValidPluginId(target.plugin_id()) ||
        !IsValidPluginVersion(target.exact_version()) || !IsValidPackageDigest(target.package_digest()) ||
        !IsValidPluginId(target.operation()) || input.remaining_timeout_ms() == 0 ||
        input.remaining_timeout_ms() > static_cast<std::uint64_t>(std::numeric_limits<int>::max()) ||
        input.max_result_bytes() == 0 || input.max_result_bytes() > std::numeric_limits<std::size_t>::max()) {
        error = "调用协议、关联、目标或期限/预算字段非法";
        return std::nullopt;
    }
    auto payload = ReadPayload(input.input(), maxInputBytes, error);
    if (!payload) {
        return std::nullopt;
    }
    TInvocation invocation;
    invocation.target = {target.plugin_id(), target.exact_version(), target.package_digest()};
    invocation.request = {input.request_id(), target.operation(), std::move(*payload)};
    invocation.remainingTimeoutMs = input.remaining_timeout_ms();
    invocation.maxResultBytes = static_cast<std::size_t>(input.max_result_bytes());
    return invocation;
}
}  // namespace
void WriteInvocation(BoundExecution invocation, std::string_view receiver, execution::v6::ExecuteRequest* output)
{
    output->Clear();
    WriteBinding(invocation.binding, output->mutable_binding());
    WriteCallFields(std::move(invocation), receiver, output);
}
std::optional<BoundExecution> ReadInvocation(
    const execution::v6::ExecuteRequest& input, std::size_t maxBytes, std::string& error
)
{
    auto invocation = ReadCallFields<BoundExecution>(input, maxBytes, error);
    if (!invocation) {
        return std::nullopt;
    }
    auto binding = ReadBinding(input.binding());
    if (!binding) {
        error = "执行请求必须携带完整任务与进程绑定";
        return std::nullopt;
    }
    invocation->binding = std::move(*binding);
    return invocation;
}
void WriteChildInvocation(
    execution_contract::ChildInvocation invocation, std::string_view receiver, task::v6::InvokeChildRequest* output
)
{
    output->Clear();
    output->set_caller_task_id(std::move(invocation.callerTaskId));
    output->set_requester_instance_id(std::move(invocation.requesterInstanceId));
    output->set_caller_plugin_instance_id(std::move(invocation.callerPluginInstanceId));
    WriteCallFields(std::move(invocation), receiver, output);
}
std::optional<execution_contract::ChildInvocation> ReadChildInvocation(
    const task::v6::InvokeChildRequest& input, std::size_t maxBytes, std::string& error
)
{
    if (!IsValidUuid(input.caller_task_id()) || !IsValidUuid(input.requester_instance_id()) ||
        (!input.caller_plugin_instance_id().empty() && !IsValidUuid(input.caller_plugin_instance_id()))) {
        error = "父任务或调用实例身份非法";
        return std::nullopt;
    }
    auto invocation = ReadCallFields<execution_contract::ChildInvocation>(input, maxBytes, error);
    if (invocation) {
        invocation->callerTaskId = input.caller_task_id();
        invocation->requesterInstanceId = input.requester_instance_id();
        invocation->callerPluginInstanceId = input.caller_plugin_instance_id();
        invocation->expectedNodeInstanceId = input.expected_instance_id();
    }
    return invocation;
}
void WriteAuthorization(
    const execution_contract::ExecutionAuthorization& authorization, std::string_view receiver,
    task::v6::AuthorizeExecutionRequest* output
)
{
    output->Clear();
    output->set_protocol_version(kExecutionProtocolVersion);
    output->set_expected_instance_id(std::string(receiver));
    output->set_request_id(authorization.requestId);
    output->set_requester_instance_id(authorization.requesterInstanceId);
    output->set_remaining_timeout_ms(authorization.remainingTimeoutMs);
    output->set_max_result_bytes(authorization.maxResultBytes);
    output->set_input_bytes(authorization.inputBytes);
    WriteBinding(authorization.binding, output->mutable_binding());
    auto* target = output->mutable_target();
    target->set_plugin_id(authorization.selection.release.pluginId);
    target->set_exact_version(authorization.selection.release.version);
    target->set_package_digest(authorization.selection.release.packageDigest);
    target->set_operation(authorization.selection.operation);
    WritePayloadSchema(authorization.selection.input, output->mutable_input_schema());
}
std::optional<execution_contract::ExecutionAuthorization> ReadAuthorization(
    const task::v6::AuthorizeExecutionRequest& input, std::size_t maxBytes, std::string& error
)
{
    auto binding = ReadBinding(input.binding());
    auto schema = ReadPayloadSchema(input.input_schema());
    PluginRelease release{input.target().plugin_id(), input.target().exact_version(), input.target().package_digest()};
    if (!binding || !schema || ValidatePluginRelease(release) || !IsValidPluginId(input.target().operation()) ||
        !IsValidRequestId(input.request_id()) || !IsValidUuid(input.requester_instance_id()) ||
        !IsValidUuid(input.expected_instance_id()) || input.protocol_version() != kExecutionProtocolVersion ||
        input.input_bytes() > maxBytes || input.max_result_bytes() == 0 ||
        input.max_result_bytes() > std::numeric_limits<std::size_t>::max() || input.remaining_timeout_ms() == 0 ||
        input.remaining_timeout_ms() > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
        error = "执行确认合同、绑定、长度或期限非法";
        return std::nullopt;
    }
    return execution_contract::ExecutionAuthorization{
        {std::move(release), input.target().operation(), std::move(*schema)},
        std::move(*binding),
        input.request_id(),
        input.remaining_timeout_ms(),
        static_cast<std::size_t>(input.max_result_bytes()),
        static_cast<std::size_t>(input.input_bytes()),
        input.requester_instance_id()
    };
}

void WriteOutcome(
    std::string_view requestId, const PluginSelection& selected, const PayloadSchema& outputSchema,
    std::string_view localPluginInstanceId, ExecutionOutcome&& outcome, execution::v6::ExecuteResponse* output
)
{
    output->Clear();
    output->set_protocol_version(kExecutionProtocolVersion);
    output->set_request_id(std::string(requestId));
    if (outcome.IsSucceeded()) {
        const auto& success = std::get<ExecutionSuccess>(outcome.value);
        const auto& storedReceipt = success.receipt;
        if (ValidatePayloadSchema(success.result.Schema()) || !IsValidUuid(storedReceipt.pluginInstanceId) ||
            success.result.Schema() != outputSchema || storedReceipt.target.pluginId != selected.release.pluginId ||
            storedReceipt.target.version != selected.release.version ||
            storedReceipt.target.packageDigest != selected.release.packageDigest ||
            storedReceipt.operation != selected.operation || !IsValidUuid(storedReceipt.pluginInstanceId) ||
            (!localPluginInstanceId.empty() && storedReceipt.pluginInstanceId != localPluginInstanceId)) {
            throw std::invalid_argument("RPC 成功值必须已具有完整输出 schema 和实际实例回执");
        }
        const auto& receipt = storedReceipt;
        auto* result = output->mutable_result();
        auto* target = result->mutable_target();
        target->set_plugin_id(receipt.target.pluginId);
        target->set_exact_version(receipt.target.version);
        target->set_package_digest(receipt.target.packageDigest);
        target->set_operation(receipt.operation);
        result->set_plugin_instance_id(receipt.pluginInstanceId);
        result->set_message(LimitMessage(outcome.message));
        WritePayload(std::move(outcome).TakeResult(), result->mutable_output());
        return;
    }
    const auto& failure = std::get<ExecutionFailure>(outcome.value);
    auto* error = output->mutable_error();
    error->set_code(ToCode(outcome.Code()));
    error->set_message(LimitMessage(outcome.message));
    error->set_execution_may_continue(outcome.ExecutionMayContinue());
    error->set_execution_not_started(outcome.WasNotStarted());
    if (failure.externalCode) {
        error->set_external_code(*failure.externalCode);
    }
    const auto bytes = std::min(kMaxDiagnosticBytes, failure.diagnostics.size());
    error->set_diagnostics(failure.diagnostics.data(), bytes);
}

ExecutionOutcome ReadOutcome(
    execution::v6::ExecuteResponse input, std::string_view requestId, const PluginSelection& selected,
    const PayloadSchema& outputSchema, std::size_t maxResultBytes
)
{
    if (input.protocol_version() != kExecutionProtocolVersion || input.request_id() != requestId) {
        return InvalidResponse("RPC 响应的版本或关联标识不一致");
    }
    if (input.has_error()) {
        const auto& error = input.error();
        const auto code = ReadCode(error.code());
        if (!code || error.message().size() > kMaxMessageBytes || error.diagnostics().size() > kMaxDiagnosticBytes) {
            return InvalidResponse("RPC 错误码或诊断长度非法");
        }
        std::optional<int> externalCode;
        if (error.has_external_code()) {
            externalCode = error.external_code();
        }
        if (error.execution_not_started() && error.execution_may_continue()) {
            return InvalidResponse("未执行证明与继续执行事实冲突");
        }
        auto failure = ExecutionOutcome::Failed(
            *code, error.message(), std::move(*input.mutable_error()->mutable_diagnostics()), externalCode,
            error.execution_may_continue()
        );
        if (error.execution_not_started()) {
            failure.ConfirmNotStarted();
        }
        return failure;
    }
    if (!input.has_result() || !MatchesTarget(input.result().target(), selected) ||
        !IsValidUuid(input.result().plugin_instance_id()) || input.result().message().size() > kMaxMessageBytes) {
        return InvalidResponse("RPC 成功响应缺少结果、实现/实例失配或超过预算");
    }
    std::string error;
    auto payload = ReadPayload(input.result().output(), maxResultBytes, error);
    if (!payload || payload->Schema() != outputSchema) {
        return InvalidResponse("RPC 输出 schema 与固定合同不一致");
    }
    if (const auto* reference = payload->Reference();
        reference && reference->producerInstanceId != input.result().plugin_instance_id()) {
        return InvalidResponse("DataRef生产者与实际输出实例不一致");
    }
    ExecutionReceipt receipt{
        {selected.release.pluginId, selected.release.version, selected.release.packageDigest},
        selected.operation,
        input.result().plugin_instance_id()
    };
    return ExecutionOutcome::Succeeded(std::move(*payload), input.result().message(), std::move(receipt));
}

}  // namespace dcp::protocol::v6

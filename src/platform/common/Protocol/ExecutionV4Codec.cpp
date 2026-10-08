#include "ExecutionV4Codec.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "Identity/Uuid.h"
#include "Net/Endpoint.h"

namespace dcp::protocol::v4 {
namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionInvocation;
using execution_contract::ExecutionOutcome;
using execution_contract::ExecutionPayload;
using execution_contract::ExecutionReceipt;
using execution_contract::PayloadEncoding;

common::v4::PayloadEncoding ToEncoding(PayloadEncoding encoding) noexcept
{
    switch (encoding) {
        case PayloadEncoding::kJson:
            return common::v4::JSON;
        case PayloadEncoding::kProtobuf:
            return common::v4::PROTOBUF;
    }
    return common::v4::PAYLOAD_ENCODING_UNSPECIFIED;
}

std::optional<PayloadEncoding> ReadEncoding(common::v4::PayloadEncoding encoding) noexcept
{
    switch (encoding) {
        case common::v4::JSON:
            return PayloadEncoding::kJson;
        case common::v4::PROTOBUF:
            return PayloadEncoding::kProtobuf;
        default:
            return std::nullopt;
    }
}

std::optional<PayloadSchema> ReadSchema(
    std::string_view id, std::uint32_t version, common::v4::PayloadEncoding encoding
)
{
    const auto decoded = ReadEncoding(encoding);
    if (!IsValidPluginId(id) || version == 0 || !decoded) {
        return std::nullopt;
    }
    return PayloadSchema{std::string(id), version, *decoded};
}

void WriteSchema(const PayloadSchema& schema, common::v4::PayloadSchema* output)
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

execution::v4::ExecutionError::Code ToCode(ExecutionCode code) noexcept
{
    using Error = execution::v4::ExecutionError;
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

std::optional<ExecutionCode> ReadCode(execution::v4::ExecutionError::Code code) noexcept
{
    using Error = execution::v4::ExecutionError;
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

bool MatchesTarget(const execution::v4::ExecutionTarget& target, const PluginSelection& selection) noexcept
{
    return target.plugin_id() == selection.pluginId && target.exact_version() == selection.version &&
           target.package_digest() == selection.packageDigest && target.operation() == selection.operation;
}

ExecutionOutcome InvalidResponse(std::string message)
{
    return ExecutionOutcome::Failed(ExecutionCode::kInternal, std::move(message), {}, std::nullopt, true);
}

}  // namespace

void WriteDataReference(const data::DataReference& reference, execution::v4::DataReference* output)
{
    output->set_node_instance_id(reference.nodeInstanceId);
    output->set_producer_instance_id(reference.producerInstanceId);
    output->set_object_id(reference.objectId);
    output->set_schema_id(reference.schemaId);
    output->set_schema_version(reference.schemaVersion);
    output->set_encoding(ToEncoding(reference.encoding));
    output->set_length(reference.length);
    output->set_sha256(reference.sha256);
}
std::optional<data::DataReference> ReadDataReference(const execution::v4::DataReference& input)
{
    const auto encoding = ReadEncoding(input.encoding());
    if (!encoding) {
        return std::nullopt;
    }
    data::DataReference reference{input.node_instance_id(), input.producer_instance_id(),
                                  input.object_id(),        input.schema_id(),
                                  input.schema_version(),   *encoding,
                                  input.length(),           input.sha256()};
    if (data::ValidateReference(reference)) {
        return std::nullopt;
    }
    return reference;
}
void WritePayload(ExecutionPayload payload, execution::v4::ExecutionPayload* output)
{
    output->Clear();
    output->set_schema_id(payload.schemaId);
    output->set_schema_version(payload.schemaVersion);
    output->set_encoding(ToEncoding(payload.encoding));
    if (const auto* reference = payload.Reference()) {
        WriteDataReference(*reference, output->mutable_data_ref());
    } else {
        output->set_data(std::move(payload).TakeInlineData());
    }
}
std::optional<ExecutionPayload> ReadPayload(
    const execution::v4::ExecutionPayload& input, std::size_t maxBytes, std::string& error
)
{
    const auto schema = ReadSchema(input.schema_id(), input.schema_version(), input.encoding());
    if (!schema) {
        error = "载荷schema或编码未知";
        return std::nullopt;
    }
    if (input.has_data()) {
        if (input.data().size() > std::min(maxBytes, data::kInlineBytes)) {
            error = "inline载荷超过64KiB或真实字节预算";
            return std::nullopt;
        }
        return ExecutionPayload{schema->id, schema->version, schema->encoding, input.data()};
    }
    if (input.has_data_ref()) {
        auto reference = ReadDataReference(input.data_ref());
        if (!reference || reference->schemaId != schema->id || reference->schemaVersion != schema->version ||
            reference->encoding != schema->encoding || reference->length > maxBytes) {
            error = "DataRef无效、schema失配或真实长度超过预算";
            return std::nullopt;
        }
        return ExecutionPayload{schema->id, schema->version, schema->encoding, std::move(*reference)};
    }
    error = "载荷缺少互斥inline/DataRef内容";
    return std::nullopt;
}

void WriteScope(const execution_contract::TaskScope& scope, execution::v4::TaskScope* output)
{
    output->set_root_task_id(scope.rootTaskId);
    output->set_task_id(scope.taskId);
    output->set_parent_task_id(scope.parentTaskId);
    output->set_scope_id(scope.scopeId);
    output->set_control_instance_id(scope.controlInstanceId);
    output->set_node_instance_id(scope.nodeInstanceId);
    output->set_plugin_instance_id(scope.pluginInstanceId);
    output->set_kind(
        scope.kind == PluginOperationKind::kWorkflow ? common::v4::PluginOperation::WORKFLOW
                                                     : common::v4::PluginOperation::COMPUTE
    );
    output->set_depth(static_cast<std::uint32_t>(scope.depth));
}

std::optional<execution_contract::TaskScope> ReadScope(const execution::v4::TaskScope& input)
{
    if (!IsValidUuid(input.root_task_id()) || !IsValidUuid(input.task_id()) || !IsValidUuid(input.scope_id()) ||
        !IsValidUuid(input.control_instance_id()) || !IsValidUuid(input.node_instance_id()) ||
        !IsValidUuid(input.plugin_instance_id()) || input.depth() > 8) {
        return std::nullopt;
    }
    if (input.depth() == 0) {
        if (input.task_id() != input.root_task_id() || !input.parent_task_id().empty()) {
            return std::nullopt;
        }
    } else if (!IsValidUuid(input.parent_task_id()) || input.task_id() == input.parent_task_id() ||
               input.task_id() == input.root_task_id() ||
               (input.depth() == 1 && input.parent_task_id() != input.root_task_id())) {
        return std::nullopt;
    }
    execution_contract::TaskScope scope;
    scope.rootTaskId = input.root_task_id();
    scope.taskId = input.task_id();
    scope.parentTaskId = input.parent_task_id();
    scope.scopeId = input.scope_id();
    scope.controlInstanceId = input.control_instance_id();
    scope.nodeInstanceId = input.node_instance_id();
    scope.pluginInstanceId = input.plugin_instance_id();
    scope.depth = input.depth();
    if (input.kind() == common::v4::PluginOperation::WORKFLOW) {
        scope.kind = PluginOperationKind::kWorkflow;
    } else if (input.kind() != common::v4::PluginOperation::COMPUTE) {
        return std::nullopt;
    }
    return scope;
}

execution::v4::ExecutionError::Code WriteExecutionCode(ExecutionCode code)
{
    return ToCode(code);
}
std::optional<ExecutionCode> ReadExecutionCode(execution::v4::ExecutionError::Code code)
{
    return ReadCode(code);
}

void WriteExecutionState(const execution_contract::ExecutionState& state, execution::v4::ExecutionState* output)
{
    output->Clear();
    WriteScope(state.scope, output->mutable_scope());
    switch (state.phase) {
        case execution_contract::ExecutionPhase::kAccepted:
            output->set_phase(execution::v4::ExecutionState::ACCEPTED);
            break;
        case execution_contract::ExecutionPhase::kReturned:
            output->set_phase(execution::v4::ExecutionState::RETURNED);
            break;
        case execution_contract::ExecutionPhase::kDrained:
            output->set_phase(execution::v4::ExecutionState::DRAINED);
            break;
    }
    if (state.terminalCode) {
        output->set_terminal_code(
            *state.terminalCode == ExecutionCode::kSucceeded ? execution::v4::ExecutionError::CODE_UNSPECIFIED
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

std::optional<execution_contract::ExecutionState> ReadExecutionState(const execution::v4::ExecutionState& input)
{
    auto scope = ReadScope(input.scope());
    if (!scope || input.progress_stage().size() > 128 ||
        (input.progress_stage().empty() &&
         (input.progress_completed() != 0 || input.progress_total() != 0 || input.progress_revision() != 0)) ||
        (input.progress_total() != 0 && input.progress_completed() > input.progress_total()) ||
        input.progress_completed() > std::numeric_limits<std::size_t>::max() ||
        input.progress_total() > std::numeric_limits<std::size_t>::max()) {
        return std::nullopt;
    }
    execution_contract::ExecutionState state{*scope, execution_contract::ExecutionPhase::kAccepted, {}, {}, {}};
    switch (input.phase()) {
        case execution::v4::ExecutionState::ACCEPTED:
            break;
        case execution::v4::ExecutionState::RETURNED:
            state.phase = execution_contract::ExecutionPhase::kReturned;
            break;
        case execution::v4::ExecutionState::DRAINED:
            state.phase = execution_contract::ExecutionPhase::kDrained;
            break;
        default:
            return std::nullopt;
    }
    if (input.has_terminal_code()) {
        if (input.terminal_code() == execution::v4::ExecutionError::CODE_UNSPECIFIED) {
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

void WriteDescriptor(const PluginDescriptor& descriptor, common::v4::PluginDescriptor* output)
{
    output->Clear();
    output->set_plugin_id(descriptor.pluginId);
    output->set_display_name(descriptor.displayName);
    output->set_source(
        descriptor.source == PluginSource::kBuiltin ? common::v4::PluginDescriptor::BUILTIN
                                                    : common::v4::PluginDescriptor::EXTERNAL
    );
    output->set_adapter(descriptor.adapter);
    output->set_version(descriptor.version);
    output->set_package_digest(descriptor.packageDigest);
    for (const auto& operation : descriptor.operations) {
        auto* encoded = output->add_operations();
        encoded->set_name(operation.name);
        WriteSchema(operation.input, encoded->mutable_input());
        WriteSchema(operation.output, encoded->mutable_output());
        encoded->set_kind(
            operation.kind == PluginOperationKind::kWorkflow ? common::v4::PluginOperation::WORKFLOW
                                                             : common::v4::PluginOperation::COMPUTE
        );
        encoded->set_visibility(
            operation.visibility == PluginOperationVisibility::kInternal ? common::v4::PluginOperation::INTERNAL
                                                                         : common::v4::PluginOperation::PUBLIC
        );
    }
    auto* limits = output->mutable_limits();
    limits->set_max_running(static_cast<std::uint32_t>(descriptor.limits.maxRunning));
    limits->set_max_queued(static_cast<std::uint32_t>(descriptor.limits.maxQueued));
    limits->set_max_queued_bytes(descriptor.limits.maxQueuedBytes);
    limits->set_max_input_bytes(descriptor.limits.maxInputBytes);
    limits->set_max_result_bytes(descriptor.limits.maxResultBytes);
}

std::optional<PluginDescriptor> ReadDescriptor(const common::v4::PluginDescriptor& input, std::string& error)
{
    error.clear();
    if (!input.has_limits() || input.operations_size() > 64 ||
        input.limits().max_queued_bytes() > std::numeric_limits<std::size_t>::max() ||
        input.limits().max_input_bytes() > std::numeric_limits<std::size_t>::max() ||
        input.limits().max_result_bytes() > std::numeric_limits<std::size_t>::max()) {
        error = "插件描述缺少容量或容量超出本平台范围";
        return std::nullopt;
    }
    PluginDescriptor descriptor;
    if (input.source() == common::v4::PluginDescriptor::BUILTIN) {
        descriptor.source = PluginSource::kBuiltin;
    } else if (input.source() == common::v4::PluginDescriptor::EXTERNAL) {
        descriptor.source = PluginSource::kExternal;
    } else {
        error = "插件来源枚举未知";
        return std::nullopt;
    }
    descriptor.pluginId = input.plugin_id();
    descriptor.displayName = input.display_name();
    descriptor.adapter = input.adapter();
    descriptor.version = input.version();
    descriptor.packageDigest = input.package_digest();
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
        if (operation.kind() == common::v4::PluginOperation::WORKFLOW) {
            decoded.kind = PluginOperationKind::kWorkflow;
        } else if (operation.kind() != common::v4::PluginOperation::COMPUTE) {
            error = "插件操作执行类别未知";
            return std::nullopt;
        }
        if (operation.visibility() == common::v4::PluginOperation::INTERNAL) {
            decoded.visibility = PluginOperationVisibility::kInternal;
        } else if (operation.visibility() != common::v4::PluginOperation::PUBLIC) {
            error = "插件操作可见性未知";
            return std::nullopt;
        }
        descriptor.operations.push_back(std::move(decoded));
    }
    if (const auto validation = ValidatePluginDescriptor(descriptor)) {
        error = *validation;
        return std::nullopt;
    }
    return descriptor;
}

void WriteAdvertisement(const PluginAdvertisement& advertisement, common::v4::PluginAdvertisement* output)
{
    output->Clear();
    WriteDescriptor(advertisement.definition, output->mutable_definition());
    output->set_max_live_sessions(static_cast<std::uint32_t>(advertisement.maxLiveSessions));
    for (const auto& capability : advertisement.enabledOperations) {
        auto* encoded = output->add_enabled_operations();
        encoded->set_operation(capability.operation);
        encoded->set_max_input_bytes(capability.maxInputBytes);
        encoded->set_max_result_bytes(capability.maxResultBytes);
    }
}

void WriteInstanceAdvertisement(
    const PluginInstanceAdvertisement& instance, common::v4::PluginInstanceAdvertisement* output
)
{
    output->Clear();
    output->set_instance_id(instance.instanceId);
    output->set_endpoint(instance.rpcEndpoint);
    output->set_instance_name(instance.instanceName);
    WriteAdvertisement(instance.advertisement, output->mutable_plugin());
}

std::optional<PluginInstanceAdvertisement> ReadInstanceAdvertisement(
    const common::v4::PluginInstanceAdvertisement& input, std::string& error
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
    return PluginInstanceAdvertisement{
        input.instance_id(), input.endpoint(), input.instance_name(), std::move(*advertisement)
    };
}

std::optional<PluginAdvertisement> ReadAdvertisement(const common::v4::PluginAdvertisement& input, std::string& error)
{
    if (!input.has_definition() || input.enabled_operations_size() > 64) {
        error = "实例广告缺少发布定义或启用操作过多";
        return std::nullopt;
    }
    auto definition = ReadDescriptor(input.definition(), error);
    if (!definition) {
        return std::nullopt;
    }
    PluginAdvertisement advertisement;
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
    if (const auto validation = ValidatePluginAdvertisement(advertisement)) {
        error = *validation;
        return std::nullopt;
    }
    return advertisement;
}

void WriteInvocation(
    ExecutionInvocation invocation, std::string_view expectedInstanceId, execution::v4::ExecuteRequest* output
)
{
    output->Clear();
    output->set_protocol_version(kExecutionProtocolVersion);
    output->set_request_id(std::move(invocation.request.requestId));
    output->set_expected_instance_id(std::string(expectedInstanceId));
    output->set_expected_plugin_instance_id(std::move(invocation.expectedPluginInstanceId));
    auto* target = output->mutable_target();
    target->set_plugin_id(std::move(invocation.target.pluginId));
    target->set_exact_version(std::move(invocation.target.version));
    target->set_package_digest(std::move(invocation.target.packageDigest));
    target->set_operation(std::move(invocation.request.operation));
    output->set_remaining_timeout_ms(invocation.remainingTimeoutMs);
    output->set_max_result_bytes(invocation.maxResultBytes);
    if (invocation.request.scope) {
        WriteScope(*invocation.request.scope, output->mutable_scope());
    }
    if (invocation.callerScope) {
        WriteScope(*invocation.callerScope, output->mutable_caller_scope());
    }
    WritePayload(std::move(invocation.request.input), output->mutable_input());
}

std::optional<ExecutionInvocation> ReadInvocation(
    const execution::v4::ExecuteRequest& input, std::size_t maxInputBytes, std::string& error
)
{
    error.clear();
    const auto& target = input.target();
    if (input.protocol_version() != kExecutionProtocolVersion || !IsValidUuid(input.expected_instance_id()) ||
        !IsValidRequestId(input.request_id()) || !IsValidPluginId(target.plugin_id()) ||
        !IsValidPluginVersion(target.exact_version()) || !IsValidPackageDigest(target.package_digest()) ||
        !IsValidPluginId(target.operation())) {
        error = "执行协议版本、关联标识、实例或精确目标非法";
        return std::nullopt;
    }
    constexpr auto kMaxWireBytes = static_cast<std::uint64_t>(std::numeric_limits<int>::max());
    if (input.remaining_timeout_ms() == 0 || input.remaining_timeout_ms() > kMaxWireBytes ||
        input.max_result_bytes() == 0 || input.max_result_bytes() > kMaxWireBytes) {
        error = "剩余期限、输入长度或结果预算非法";
        return std::nullopt;
    }
    auto payload = ReadPayload(input.input(), maxInputBytes, error);
    if (!payload) {
        return std::nullopt;
    }
    ExecutionInvocation invocation;
    invocation.target = {target.plugin_id(), target.exact_version(), target.package_digest()};
    invocation.request = {input.request_id(), target.operation(), std::move(*payload)};
    invocation.remainingTimeoutMs = input.remaining_timeout_ms();
    invocation.maxResultBytes = static_cast<std::size_t>(input.max_result_bytes());
    if (!input.expected_plugin_instance_id().empty() && !IsValidUuid(input.expected_plugin_instance_id())) {
        error = "固定插件进程实例身份非法";
        return std::nullopt;
    }
    invocation.expectedPluginInstanceId = input.expected_plugin_instance_id();
    if (input.has_scope()) {
        invocation.request.scope = ReadScope(input.scope());
        if (!invocation.request.scope) {
            error = "执行任务作用域的身份、父子关系或深度非法";
            return std::nullopt;
        }
    }
    if (input.has_caller_scope()) {
        invocation.callerScope = ReadScope(input.caller_scope());
        if (!invocation.callerScope || invocation.callerScope->kind != PluginOperationKind::kWorkflow) {
            error = "子调用发起作用域非法或不属于 Workflow";
            return std::nullopt;
        }
    }
    return invocation;
}

void WriteOutcome(
    std::string_view requestId, const PluginSelection& selected, const PayloadSchema& outputSchema,
    std::string_view localPluginInstanceId, ExecutionOutcome outcome, execution::v4::ExecuteResponse* output
)
{
    output->Clear();
    output->set_protocol_version(kExecutionProtocolVersion);
    output->set_request_id(std::string(requestId));
    if (outcome.IsSucceeded()) {
        const auto& result = outcome.Result();
        if (!result.schemaId.empty() &&
            !(PayloadSchema{result.schemaId, result.schemaVersion, result.encoding} == outputSchema)) {
            outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "执行器输出 schema 与登记合同不一致");
        }
    }
    if (outcome.IsSucceeded()) {
        std::string instanceId(localPluginInstanceId);
        const auto& storedReceipt = outcome.Receipt();
        if (storedReceipt) {
            const auto& receipt = *storedReceipt;
            if (receipt.target.pluginId != selected.pluginId || receipt.target.version != selected.version ||
                receipt.target.packageDigest != selected.packageDigest || receipt.operation != selected.operation) {
                outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "成功回执与固定实现不一致");
            } else {
                instanceId = receipt.pluginInstanceId;
            }
        }
        if (outcome.IsSucceeded() && !IsValidUuid(instanceId)) {
            outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "成功回执缺少有效的算法进程实例");
        }
        if (outcome.IsSucceeded()) {
            auto* result = output->mutable_result();
            auto* target = result->mutable_target();
            target->set_plugin_id(selected.pluginId);
            target->set_exact_version(selected.version);
            target->set_package_digest(selected.packageDigest);
            target->set_operation(selected.operation);
            result->set_plugin_instance_id(std::move(instanceId));
            result->set_message(LimitMessage(outcome.Message()));
            auto payload = std::move(outcome).TakeResult();
            payload.schemaId = outputSchema.id;
            payload.schemaVersion = outputSchema.version;
            payload.encoding = outputSchema.encoding;
            WritePayload(std::move(payload), result->mutable_output());
            return;
        }
    }
    auto* error = output->mutable_error();
    error->set_code(ToCode(outcome.Code()));
    error->set_message(LimitMessage(outcome.Message()));
    error->set_execution_may_continue(outcome.ExecutionMayContinue());
    error->set_execution_not_started(outcome.WasNotStarted());
    if (outcome.ExternalCode()) {
        error->set_external_code(outcome.ExternalCode().value_or(0));
    }
    const auto bytes = std::min(kMaxDiagnosticBytes, outcome.Diagnostics().size());
    error->set_diagnostics(outcome.Diagnostics().data(), bytes);
}

ExecutionOutcome ReadOutcome(
    execution::v4::ExecuteResponse input, std::string_view requestId, const PluginSelection& selected,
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
    if (!payload || !(PayloadSchema{payload->schemaId, payload->schemaVersion, payload->encoding} == outputSchema)) {
        return InvalidResponse("RPC 输出 schema 与固定合同不一致");
    }
    if (const auto* reference = payload->Reference();
        reference && reference->producerInstanceId != input.result().plugin_instance_id()) {
        return InvalidResponse("DataRef生产者与实际输出实例不一致");
    }
    ExecutionReceipt receipt{
        {selected.pluginId, selected.version, selected.packageDigest},
        selected.operation,
        input.result().plugin_instance_id()
    };
    return ExecutionOutcome::Succeeded(std::move(*payload), input.result().message(), std::move(receipt));
}

}  // namespace dcp::protocol::v4

#include "ExecutionV3Codec.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "Identity/Uuid.h"

namespace dcp::protocol {
namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionInvocation;
using execution_contract::ExecutionOutcome;
using execution_contract::ExecutionPayload;
using execution_contract::ExecutionReceipt;
using execution_contract::PayloadEncoding;

common::v3::PayloadEncoding ToEncoding(PayloadEncoding encoding) noexcept
{
    switch (encoding) {
        case PayloadEncoding::kJson:
            return common::v3::JSON;
        case PayloadEncoding::kProtobuf:
            return common::v3::PROTOBUF;
    }
    return common::v3::PAYLOAD_ENCODING_UNSPECIFIED;
}

std::optional<PayloadEncoding> ReadEncoding(common::v3::PayloadEncoding encoding) noexcept
{
    switch (encoding) {
        case common::v3::JSON:
            return PayloadEncoding::kJson;
        case common::v3::PROTOBUF:
            return PayloadEncoding::kProtobuf;
        default:
            return std::nullopt;
    }
}

std::optional<PayloadSchema> ReadSchema(
    std::string_view id, std::uint32_t version, common::v3::PayloadEncoding encoding
)
{
    const auto decoded = ReadEncoding(encoding);
    if (!IsValidPluginId(id) || version == 0 || !decoded) {
        return std::nullopt;
    }
    return PayloadSchema{std::string(id), version, *decoded};
}

void WriteSchema(const PayloadSchema& schema, common::v3::PayloadSchema* output)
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

execution::v3::ExecutionError::Code ToCode(ExecutionCode code) noexcept
{
    using Error = execution::v3::ExecutionError;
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
        case ExecutionCode::kSucceeded:
        case ExecutionCode::kInternal:
        case ExecutionCode::kCancelled:
        case ExecutionCode::kStopping:
        case ExecutionCode::kNotDispatched:
            return Error::INTERNAL;
    }
    return Error::INTERNAL;
}

std::optional<ExecutionCode> ReadCode(execution::v3::ExecutionError::Code code) noexcept
{
    using Error = execution::v3::ExecutionError;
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
        default:
            return std::nullopt;
    }
}

bool MatchesTarget(const execution::v3::ExecutionTarget& target, const PluginSelection& selection) noexcept
{
    return target.plugin_id() == selection.pluginId && target.exact_version() == selection.version &&
           target.package_digest() == selection.packageDigest && target.operation() == selection.operation;
}

ExecutionOutcome InvalidResponse(std::string message)
{
    return ExecutionOutcome::Failed(ExecutionCode::kInternal, std::move(message), {}, std::nullopt, true);
}

}  // namespace

void WriteDescriptor(const PluginDescriptor& descriptor, common::v3::PluginDescriptor* output)
{
    for (const auto& operation : descriptor.operations) {
        if (operation.kind != PluginOperationKind::kCompute ||
            operation.visibility != PluginOperationVisibility::kPublic) {
            throw std::invalid_argument("v3 不能表达 Workflow 或内部操作，必须使用 v4 适配器");
        }
    }
    output->Clear();
    output->set_plugin_id(descriptor.pluginId);
    output->set_display_name(descriptor.displayName);
    output->set_source(
        descriptor.source == PluginSource::kBuiltin ? common::v3::PluginDescriptor::BUILTIN
                                                    : common::v3::PluginDescriptor::EXTERNAL
    );
    output->set_adapter(descriptor.adapter);
    output->set_version(descriptor.version);
    output->set_package_digest(descriptor.packageDigest);
    for (const auto& operation : descriptor.operations) {
        auto* encoded = output->add_operations();
        encoded->set_name(operation.name);
        WriteSchema(operation.input, encoded->mutable_input());
        WriteSchema(operation.output, encoded->mutable_output());
    }
    auto* limits = output->mutable_limits();
    limits->set_max_running(static_cast<std::uint32_t>(descriptor.limits.maxRunning));
    limits->set_max_queued(static_cast<std::uint32_t>(descriptor.limits.maxQueued));
    limits->set_max_queued_bytes(descriptor.limits.maxQueuedBytes);
    limits->set_max_input_bytes(descriptor.limits.maxInputBytes);
    limits->set_max_result_bytes(descriptor.limits.maxResultBytes);
}

std::optional<PluginDescriptor> ReadDescriptor(const common::v3::PluginDescriptor& input, std::string& error)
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
    if (input.source() == common::v3::PluginDescriptor::BUILTIN) {
        descriptor.source = PluginSource::kBuiltin;
    } else if (input.source() == common::v3::PluginDescriptor::EXTERNAL) {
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
        descriptor.operations.push_back({operation.name(), *inputSchema, *outputSchema});
    }
    if (const auto validation = ValidatePluginDescriptor(descriptor)) {
        error = *validation;
        return std::nullopt;
    }
    return descriptor;
}

void WriteInvocation(
    ExecutionInvocation invocation, std::string_view expectedInstanceId, execution::v3::ExecuteRequest* output
)
{
    output->Clear();
    output->set_protocol_version(kExecutionProtocolVersion);
    output->set_request_id(std::move(invocation.request.requestId));
    output->set_expected_instance_id(std::string(expectedInstanceId));
    auto* target = output->mutable_target();
    target->set_plugin_id(std::move(invocation.target.pluginId));
    target->set_exact_version(std::move(invocation.target.version));
    target->set_package_digest(std::move(invocation.target.packageDigest));
    target->set_operation(std::move(invocation.request.operation));
    output->set_remaining_timeout_ms(invocation.remainingTimeoutMs);
    output->set_max_result_bytes(invocation.maxResultBytes);
    auto* input = output->mutable_input();
    input->set_schema_id(std::move(invocation.request.input.schemaId));
    input->set_schema_version(invocation.request.input.schemaVersion);
    input->set_encoding(ToEncoding(invocation.request.input.encoding));
    input->set_data(std::move(invocation.request.input.InlineData()));
}

std::optional<ExecutionInvocation> ReadInvocation(
    const execution::v3::ExecuteRequest& input, std::size_t maxInputBytes, std::string& error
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
        input.max_result_bytes() == 0 || input.max_result_bytes() > kMaxWireBytes ||
        input.input().data().size() > maxInputBytes) {
        error = "剩余期限、输入长度或结果预算非法";
        return std::nullopt;
    }
    const auto schema = ReadSchema(input.input().schema_id(), input.input().schema_version(), input.input().encoding());
    if (!schema) {
        error = "执行输入 schema 或编码未知";
        return std::nullopt;
    }
    ExecutionInvocation invocation;
    invocation.target = {target.plugin_id(), target.exact_version(), target.package_digest()};
    invocation.request = {
        input.request_id(), target.operation(), {schema->id, schema->version, schema->encoding, input.input().data()}
    };
    invocation.remainingTimeoutMs = input.remaining_timeout_ms();
    invocation.maxResultBytes = static_cast<std::size_t>(input.max_result_bytes());
    return invocation;
}

void WriteOutcome(
    std::string_view requestId, const PluginSelection& selected, const PayloadSchema& outputSchema,
    std::string_view localPluginInstanceId, ExecutionOutcome outcome, execution::v3::ExecuteResponse* output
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
            auto* payload = result->mutable_output();
            payload->set_schema_id(outputSchema.id);
            payload->set_schema_version(outputSchema.version);
            payload->set_encoding(ToEncoding(outputSchema.encoding));
            payload->set_data(std::move(outcome).TakeResultData());
            return;
        }
    }
    auto* error = output->mutable_error();
    error->set_code(ToCode(outcome.Code()));
    error->set_message(LimitMessage(outcome.Message()));
    error->set_execution_may_continue(outcome.ExecutionMayContinue());
    if (outcome.ExternalCode()) {
        error->set_external_code(outcome.ExternalCode().value_or(0));
    }
    const auto bytes = std::min(kMaxDiagnosticBytes, outcome.Diagnostics().size());
    error->set_diagnostics(outcome.Diagnostics().data(), bytes);
}

ExecutionOutcome ReadOutcome(
    execution::v3::ExecuteResponse input, std::string_view requestId, const PluginSelection& selected,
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
        return ExecutionOutcome::Failed(
            *code, error.message(), std::move(*input.mutable_error()->mutable_diagnostics()), externalCode,
            error.execution_may_continue()
        );
    }
    if (!input.has_result() || !MatchesTarget(input.result().target(), selected) ||
        !IsValidUuid(input.result().plugin_instance_id()) || input.result().output().data().size() > maxResultBytes ||
        input.result().message().size() > kMaxMessageBytes) {
        return InvalidResponse("RPC 成功响应缺少结果、实现/实例失配或超过预算");
    }
    const auto schema = ReadSchema(
        input.result().output().schema_id(), input.result().output().schema_version(),
        input.result().output().encoding()
    );
    if (!schema || !(*schema == outputSchema)) {
        return InvalidResponse("RPC 输出 schema 与固定合同不一致");
    }
    ExecutionReceipt receipt{
        {selected.pluginId, selected.version, selected.packageDigest},
        selected.operation,
        input.result().plugin_instance_id()
    };
    ExecutionPayload result{
        schema->id, schema->version, schema->encoding,
        std::move(*input.mutable_result()->mutable_output()->mutable_data())
    };
    return ExecutionOutcome::Succeeded(std::move(result), input.result().message(), std::move(receipt));
}

}  // namespace dcp::protocol

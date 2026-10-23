
#include "ExecutionCodec.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

#include "contracts/PluginVersion.h"
#include "dcp/ProtocolNamespaces.h"
#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"

namespace dcp::protocol {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionFailure;
using execution_contract::PayloadEncoding;
namespace {
// DNS 主机最多 253 字节，另加冒号和最多 5 位端口；超长前导零端口不作为线上规范地址接纳。
constexpr std::size_t kMaxAdvertisedEndpointBytes = 253 + 1 + 5;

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

bool MatchesTarget(const rpc::execution::ExecutionTarget& target, const PluginSelection& selection) noexcept
{
    return target.plugin_id() == selection.release.pluginId && target.exact_version() == selection.release.version &&
           target.operation() == selection.operation;
}

}  // namespace

rpc::execution::PayloadEncoding WritePayloadEncoding(PayloadEncoding encoding)
{
    switch (encoding) {
        case PayloadEncoding::kUnspecified:
            break;
        case PayloadEncoding::kJson:
            return rpc::execution::JSON;
        case PayloadEncoding::kProtobuf:
            return rpc::execution::PROTOBUF;
        case PayloadEncoding::kBinary:
            return rpc::execution::BINARY;
    }
    throw std::invalid_argument("载荷编码未指定或非法");
}

std::optional<PayloadEncoding> ReadPayloadEncoding(rpc::execution::PayloadEncoding encoding)
{
    switch (encoding) {
        case rpc::execution::JSON:
            return PayloadEncoding::kJson;
        case rpc::execution::PROTOBUF:
            return PayloadEncoding::kProtobuf;
        case rpc::execution::BINARY:
            return PayloadEncoding::kBinary;
        default:
            return std::nullopt;
    }
}

rpc::execution::ExecutionError::Code WriteExecutionCode(ExecutionCode code)
{
    using Error = rpc::execution::ExecutionError;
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
    throw std::invalid_argument("执行状态码无效");
}

std::optional<ExecutionCode> ReadExecutionCode(rpc::execution::ExecutionError::Code code)
{
    using Error = rpc::execution::ExecutionError;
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

void WriteExecutionError(const ExecutionFailure& failure, std::string message, rpc::execution::ExecutionError* output)
{
    if (failure.code == ExecutionCode::kSucceeded) {
        throw std::invalid_argument("错误分支必须使用合法失败码");
    }
    rpc::execution::ExecutionError::Fact fact;
    switch (failure.fact) {
        case execution_contract::ExecutionFact::kUnspecified:
            fact = rpc::execution::ExecutionError::FACT_UNSPECIFIED;
            break;
        case execution_contract::ExecutionFact::kNotStarted:
            fact = rpc::execution::ExecutionError::NOT_STARTED;
            break;
        case execution_contract::ExecutionFact::kMayContinue:
            fact = rpc::execution::ExecutionError::MAY_CONTINUE;
            break;
        default:
            throw std::invalid_argument("错误执行事实非法");
    }
    const auto code = WriteExecutionCode(failure.code);
    output->Clear();
    output->set_code(code);
    output->set_message(LimitMessage(std::move(message)));
    output->set_fact(fact);
    if (failure.externalCode) {
        output->set_external_code(*failure.externalCode);
    }
    output->set_diagnostics(failure.diagnostics.data(), std::min(kMaxDiagnosticBytes, failure.diagnostics.size()));
}

bool ReadExecutionError(const rpc::execution::ExecutionError& input, ExecutionFailure& failure, std::string& message)
{
    const auto code = ReadExecutionCode(input.code());
    if (!code || *code == ExecutionCode::kSucceeded || input.message().size() > kMaxMessageBytes ||
        input.diagnostics().size() > kMaxDiagnosticBytes ||
        !rpc::execution::ExecutionError_Fact_IsValid(input.fact())) {
        return false;
    }
    auto fact = execution_contract::ExecutionFact::kUnspecified;
    if (input.fact() == rpc::execution::ExecutionError::MAY_CONTINUE) {
        fact = execution_contract::ExecutionFact::kMayContinue;
    } else if (input.fact() == rpc::execution::ExecutionError::NOT_STARTED) {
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

TaskDeliveryReadResult ReadTaskDeliveryResponse(const rpc::task::QueryTaskDeliveryResponse& input)
{
    if (input.has_state() && rpc::task::TaskDeliveryState_IsValid(input.state()) &&
        input.state() != rpc::task::DELIVERY_UNSPECIFIED) {
        return input.state();
    }
    ExecutionFailure failure{
        ExecutionCode::kTransportFailure, {}, std::nullopt, execution_contract::ExecutionFact::kMayContinue
    };
    std::string message = "投递查询响应分支、状态或错误非法";
    if (input.has_error() && ReadExecutionError(input.error(), failure, message)) {
        // 查询错误不能证明算法未启动，即使远端误带了 NOT_STARTED。
        failure.fact = execution_contract::ExecutionFact::kMayContinue;
    }
    return TaskReport{std::move(failure), std::move(message)};
}

void WriteExecutionState(const execution_contract::ExecutionState& state, rpc::execution::ExecutionState* output)
{
    output->Clear();
    output->set_task_id(state.taskId);
    switch (state.phase) {
        case execution_contract::ExecutionPhase::kAccepted:
            output->set_phase(rpc::execution::ExecutionState::ACCEPTED);
            break;
        case execution_contract::ExecutionPhase::kReturned:
            output->set_phase(rpc::execution::ExecutionState::RETURNED);
            break;
        case execution_contract::ExecutionPhase::kDrained:
            output->set_phase(rpc::execution::ExecutionState::DRAINED);
            break;
        default:
            throw std::invalid_argument("执行阶段非法");
    }
    if (state.terminalCode) {
        output->set_terminal_code(WriteExecutionCode(*state.terminalCode));
    }
    if (state.stopReason) {
        output->set_stop_reason(WriteExecutionCode(*state.stopReason));
    }
    if (state.progress) {
        output->set_progress_stage(state.progress->stage);
        output->set_progress_completed(state.progress->completed);
        output->set_progress_total(state.progress->total);
        output->set_progress_revision(state.progress->revision);
    }
}

std::optional<execution_contract::ExecutionState> ReadExecutionState(const rpc::execution::ExecutionState& input)
{
    const auto& taskId = input.task_id();
    if (!IsValidUuid(taskId) || input.progress_stage().size() > 128 ||
        (input.progress_stage().empty() &&
         (input.progress_completed() != 0 || input.progress_total() != 0 || input.progress_revision() != 0)) ||
        (input.progress_total() != 0 && input.progress_completed() > input.progress_total()) ||
        input.progress_completed() > std::numeric_limits<std::size_t>::max() ||
        input.progress_total() > std::numeric_limits<std::size_t>::max()) {
        return std::nullopt;
    }
    execution_contract::ExecutionState state;
    state.taskId = taskId;
    switch (input.phase()) {
        case rpc::execution::ExecutionState::ACCEPTED:
            break;
        case rpc::execution::ExecutionState::RETURNED:
            state.phase = execution_contract::ExecutionPhase::kReturned;
            break;
        case rpc::execution::ExecutionState::DRAINED:
            state.phase = execution_contract::ExecutionPhase::kDrained;
            break;
        default:
            return std::nullopt;
    }
    if (input.has_terminal_code()) {
        state.terminalCode = ReadExecutionCode(input.terminal_code());
        if (!state.terminalCode) {
            return std::nullopt;
        }
    }
    if (input.has_stop_reason()) {
        state.stopReason = ReadExecutionCode(input.stop_reason());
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

ExecutionStateReadResult ReadExecutionStateResponse(
    const rpc::execution::ExecutionStateResponse& input, std::string_view taskId
)
{
    if (input.has_state()) {
        auto state = ReadExecutionState(input.state());
        if (state && state->taskId == taskId) {
            return std::move(*state);
        }
        return std::string("执行状态查询响应的任务关联或状态非法");
    }
    if (input.has_unknown() && input.unknown()) {
        return std::monostate{};
    }
    if (input.has_error()) {
        ExecutionFailure failure;
        std::string message;
        if (ReadExecutionError(input.error(), failure, message)) {
            return "执行状态查询被拒绝，code=" + rpc::execution::ExecutionError_Code_Name(input.error().code()) + "：" +
                   message;
        }
        return std::string("执行状态查询错误分支非法");
    }
    return std::string("执行状态查询缺少有效响应分支");
}

namespace {
void WritePublication(const PluginAdvertisement& publication, rpc::common::PluginPublication* output)
{
    const auto& release = publication.contract.release;

    const auto& operations = publication.contract.operations;
    const auto& capacity = publication.publishedLimits;

    output->Clear();
    output->set_plugin_id(release.pluginId);
    output->set_display_name(publication.displayName);
    output->set_version(release.version);
    for (const auto& operation : operations) {
        auto* encoded = output->add_operations();
        encoded->set_name(operation.name);
        encoded->set_input_encoding(WritePayloadEncoding(operation.inputEncoding));
        encoded->set_output_encoding(WritePayloadEncoding(operation.outputEncoding));
    }
    auto* limits = output->mutable_limits();
    limits->set_max_running(capacity.maxActiveExecutions);
    limits->set_max_queued(capacity.maxQueuedTasks);
    limits->set_max_queued_size(capacity.maxQueuedInputBytes);
    limits->set_max_input_size(capacity.maxInputBytes);
    limits->set_max_result_size(capacity.maxResultBytes);
}

std::optional<PluginAdvertisement> ReadPublicationFields(
    const rpc::common::PluginPublication& input, std::string& error
)
{
    error.clear();
    if (!input.has_limits() || static_cast<std::size_t>(input.operations_size()) > kMaxPluginOperationCount ||
        input.limits().max_queued_size() > std::numeric_limits<std::size_t>::max() ||
        input.limits().max_input_size() > std::numeric_limits<std::size_t>::max() ||
        input.limits().max_result_size() > std::numeric_limits<std::size_t>::max()) {
        error = "插件描述缺少容量或容量超出本平台范围";
        return std::nullopt;
    }
    // 在构造拥有型业务值前限制线上字符串；完整发布语义仍由目录的唯一接纳入口校验。
    if (input.plugin_id().size() > kMaxPluginIdBytes || input.display_name().size() > kMaxPluginDisplayNameBytes ||
        input.version().size() > kMaxPluginVersionBytes) {
        error = "插件发布身份、展示名或版本超过元数据长度上限";
        return std::nullopt;
    }
    for (const auto& operation : input.operations()) {
        if (operation.name().size() > kMaxPluginOperationNameBytes) {
            error = "插件操作名称超过元数据长度上限";
            return std::nullopt;
        }
    }
    PluginAdvertisement descriptor;
    descriptor.contract.release.pluginId = input.plugin_id();
    descriptor.displayName = input.display_name();
    descriptor.contract.release.version = input.version();
    descriptor.publishedLimits.maxActiveExecutions = input.limits().max_running();
    descriptor.publishedLimits.maxQueuedTasks = input.limits().max_queued();
    descriptor.publishedLimits.maxQueuedInputBytes = static_cast<std::size_t>(input.limits().max_queued_size());
    descriptor.publishedLimits.maxInputBytes = static_cast<std::size_t>(input.limits().max_input_size());
    descriptor.publishedLimits.maxResultBytes = static_cast<std::size_t>(input.limits().max_result_size());
    descriptor.contract.operations.reserve(static_cast<std::size_t>(input.operations_size()));
    for (const auto& operation : input.operations()) {
        const auto inputEncoding = ReadPayloadEncoding(operation.input_encoding());
        const auto outputEncoding = ReadPayloadEncoding(operation.output_encoding());
        if (!inputEncoding || !outputEncoding) {
            error = "插件操作的输入输出编码非法";
            return std::nullopt;
        }
        PluginOperation decoded{operation.name(), *inputEncoding, *outputEncoding};
        descriptor.contract.operations.push_back(std::move(decoded));
    }
    return descriptor;
}

void WriteAdvertisement(const PluginAdvertisement& advertisement, rpc::common::PluginAdvertisement* output)
{
    output->Clear();
    WritePublication(advertisement, output->mutable_definition());
    const auto& operations = advertisement.enabledOperations;
    const auto maxLiveSessions = advertisement.maxLiveSessions;

    output->set_max_live_sessions(maxLiveSessions);
    output->set_max_running(advertisement.maxActiveExecutions);
    for (const auto& capability : operations) {
        auto* encoded = output->add_enabled_operations();
        encoded->set_operation(capability.operation.name);
        encoded->set_max_input_size(capability.maxInputBytes);
        encoded->set_max_result_size(capability.maxResultBytes);
    }
}
std::optional<PluginAdvertisement> ReadAdvertisement(const rpc::common::PluginAdvertisement& input, std::string& error)
{
    if (!input.has_definition() ||
        static_cast<std::size_t>(input.enabled_operations_size()) > kMaxPluginOperationCount) {
        error = "实例广告缺少发布定义或启用操作过多";
        return std::nullopt;
    }
    auto definition = ReadPublicationFields(input.definition(), error);
    if (!definition) {
        return std::nullopt;
    }
    PluginAdvertisement advertisement;
    advertisement = std::move(*definition);
    advertisement.maxLiveSessions = input.max_live_sessions();
    advertisement.maxActiveExecutions = input.max_running();
    for (const auto& capability : input.enabled_operations()) {
        if (capability.operation().size() > kMaxPluginOperationNameBytes ||
            capability.max_input_size() > std::numeric_limits<std::size_t>::max() ||
            capability.max_result_size() > std::numeric_limits<std::size_t>::max()) {
            error = "实例操作名称或容量超出本平台范围";
            return std::nullopt;
        }
        const auto* operation = FindPluginOperation(advertisement.contract.operations, capability.operation());
        if (!operation) {
            error = "实例启用操作不属于完整发布合同：" + capability.operation();
            return std::nullopt;
        }
        advertisement.enabledOperations.push_back(
            {*operation, static_cast<std::size_t>(capability.max_input_size()),
             static_cast<std::size_t>(capability.max_result_size())}
        );
    }
    return advertisement;
}
}  // namespace

void WriteInstanceAdvertisement(
    const PluginInstanceAdvertisement& instance, rpc::common::PluginInstanceAdvertisement* output
)
{
    output->Clear();
    output->set_instance_id(instance.instanceId);
    output->set_endpoint(instance.rpcEndpoint);
    output->set_instance_name(instance.instanceName);
    output->set_process_id(instance.processId);
    output->set_process_start_ticks(instance.processStartTicks);
    WriteAdvertisement(instance.advertisement, output->mutable_plugin());
}

std::optional<PluginInstanceAdvertisement> ReadInstanceAdvertisement(
    const rpc::common::PluginInstanceAdvertisement& input, std::string& error
)
{
    if (!IsValidUuid(input.instance_id()) || input.endpoint().size() > kMaxAdvertisedEndpointBytes ||
        !net::IsValidAdvertisedEndpoint(input.endpoint()) || input.instance_name().empty() ||
        input.instance_name().size() > kMaxPluginInstanceNameBytes ||
        std::any_of(input.instance_name().begin(), input.instance_name().end(), [](unsigned char value) {
            return value < 32 || value == 127;
        })) {
        error = "插件实例广告的身份、端点或展示名称无效";
        return std::nullopt;
    }
    if ((input.process_id() == 0) != (input.process_start_ticks() == 0) ||
        input.process_id() > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        input.process_start_ticks() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        error = "插件进程 PID 与启动 tick 必须同时报告，且在本机整数范围内";
        return std::nullopt;
    }
    auto advertisement = ReadAdvertisement(input.plugin(), error);
    if (!advertisement) {
        return std::nullopt;
    }
    return PluginInstanceAdvertisement{input.instance_id(),       input.endpoint(),   input.instance_name(),
                                       std::move(*advertisement), input.process_id(), input.process_start_ticks()};
}

namespace {
void WriteBinding(const execution_contract::ExecutionBinding& binding, rpc::execution::ExecutionBinding* output)
{
    output->set_task_id(binding.taskId);
    output->set_root_task_id(binding.rootTaskId);
    output->set_control_instance_id(binding.controlInstanceId);
    output->set_node_instance_id(binding.nodeInstanceId);
    output->set_plugin_instance_id(binding.pluginInstanceId);
}
std::optional<execution_contract::ExecutionBinding> ReadBinding(const rpc::execution::ExecutionBinding& input)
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

void WriteAssignment(
    const execution_contract::ExecutionAssignment& assignment, std::chrono::steady_clock::time_point deadline,
    rpc::task::TaskAssignment* output
)
{
    output->Clear();
    const auto& release = assignment.selection.release;
    auto* target = output->mutable_target();
    target->set_plugin_id(release.pluginId);
    target->set_exact_version(release.version);
    target->set_operation(assignment.selection.operation);
    WriteBinding(assignment.binding, output->mutable_binding());
    output->set_request_id(assignment.requestId);
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    const auto remainingTimeoutMs = static_cast<std::uint64_t>(std::max<std::int64_t>(0, remaining));
    output->set_remaining_timeout(remainingTimeoutMs);
}
std::optional<execution_contract::ExecutionAssignment> ReadAssignment(
    const rpc::task::TaskAssignment& input, std::string& error
)
{
    PluginRelease release{input.target().plugin_id(), input.target().exact_version()};
    auto binding = ReadBinding(input.binding());
    if (!binding || ValidatePluginRelease(release) || input.target().operation().empty() ||
        input.target().operation().size() > kMaxPluginOperationNameBytes || input.request_id().empty() ||
        input.request_id().size() > 128 || input.remaining_timeout() == 0 ||
        input.remaining_timeout() > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
        error = "首次任务下发的绑定、发布、关联或期限非法";
        return std::nullopt;
    }
    return execution_contract::ExecutionAssignment{
        {std::move(release), input.target().operation()}, std::move(*binding), input.request_id()
    };
}
void WriteChildMetadata(
    const TaskStreamChildRequest& child, std::string_view requester, std::string_view receiver,
    rpc::workflow::ChildTaskHeader* output
)
{
    output->Clear();
    output->set_plugin_id(child.operation.pluginId);
    output->set_operation(child.operation.operation);
    output->set_request_id(child.request.requestId);
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(child.request.deadline - std::chrono::steady_clock::now())
            .count();
    const auto remainingTimeoutMs = static_cast<std::uint64_t>(std::max<std::int64_t>(0, remaining));
    output->set_remaining_timeout(remainingTimeoutMs);
    output->set_caller_task_id(child.caller.taskId);
    output->set_caller_node_instance_id(child.caller.nodeInstanceId);
    output->set_requester_instance_id(std::string(requester));
    output->set_caller_plugin_instance_id(child.caller.pluginInstanceId);
    output->set_expected_instance_id(std::string(receiver));
}
std::optional<TaskStreamChildRequest> ReadChildMetadata(
    const rpc::workflow::ChildTaskHeader& input, std::chrono::steady_clock::time_point receivedAt, std::string& error
)
{
    if (input.plugin_id().empty() || input.plugin_id().size() > kMaxPluginIdBytes || input.operation().empty() ||
        input.operation().size() > kMaxPluginOperationNameBytes || input.request_id().empty() ||
        input.request_id().size() > 128 || !IsValidUuid(input.caller_task_id()) ||
        !IsValidUuid(input.caller_node_instance_id()) || !IsValidUuid(input.requester_instance_id()) ||
        !IsValidUuid(input.caller_plugin_instance_id()) || !IsValidUuid(input.expected_instance_id()) ||
        input.remaining_timeout() == 0 ||
        input.remaining_timeout() > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
        error = "子调用缺少合法操作、父来源、关联或期限";
        return std::nullopt;
    }
    TaskStreamChildRequest child;
    child.operation = {input.plugin_id(), input.operation()};
    child.caller = {input.caller_task_id(), input.caller_plugin_instance_id(), input.caller_node_instance_id()};
    child.request.requestId = input.request_id();
    child.request.maxResultSize = 0;
    child.request.deadline = receivedAt + std::chrono::milliseconds(input.remaining_timeout());
    return child;
}

void WriteSelectedOperation(
    const TaskStreamContract& contract, std::uint64_t remainingTimeout, rpc::workflow::SelectedOperation* output
)
{
    output->Clear();
    auto* target = output->mutable_target();
    target->set_plugin_id(contract.selection.release.pluginId);
    target->set_exact_version(contract.selection.release.version);
    target->set_operation(contract.selection.operation);
    output->set_input_encoding(WritePayloadEncoding(contract.inputEncoding));
    output->set_output_encoding(WritePayloadEncoding(contract.outputEncoding));
    output->set_plugin_instance_id(contract.pluginInstanceId);
    output->set_remaining_timeout(remainingTimeout);
    output->set_max_result_size(contract.request.maxResultSize);
}

std::variant<TaskStreamContract, TaskReport> ReadSelectedOperation(
    const rpc::workflow::SelectedOperation& selected, const TaskStreamChildRequest& child,
    std::chrono::steady_clock::time_point startedAt, std::chrono::steady_clock::time_point receivedAt,
    std::uint64_t requestedTimeout
)
{
    const auto inputEncoding = ReadPayloadEncoding(selected.input_encoding());
    const auto outputEncoding = ReadPayloadEncoding(selected.output_encoding());
    const PluginSelection selection{
        {selected.target().plugin_id(), selected.target().exact_version()}, selected.target().operation()
    };
    if (!inputEncoding || !outputEncoding || ValidatePluginRelease(selection.release) ||
        child.operation.pluginId != selection.release.pluginId || child.operation.operation != selection.operation ||
        !IsValidUuid(selected.plugin_instance_id()) || selected.max_result_size() == 0 ||
        selected.max_result_size() > std::numeric_limits<std::size_t>::max() || selected.remaining_timeout() == 0 ||
        selected.remaining_timeout() > requestedTimeout ||
        selected.remaining_timeout() > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
        return TaskReport{
            ExecutionFailure::Create(
                ExecutionCode::kTransportFailure, {}, std::nullopt, execution_contract::ExecutionFact::kMayContinue
            ),
            "子调用握手缺少有效操作合同或扩大了期限"
        };
    }
    TaskStreamContract contract;
    contract.request = child.request;
    contract.request.maxResultSize = static_cast<std::size_t>(selected.max_result_size());
    contract.request.deadline = TightenTaskDeadline(child.request.deadline, startedAt, selected.remaining_timeout());
    if (receivedAt >= contract.request.deadline) {
        return TaskReport{
            ExecutionFailure::Create(
                ExecutionCode::kTimeout, {}, std::nullopt, execution_contract::ExecutionFact::kMayContinue
            ),
            "子调用握手完成前冻结期限已到"
        };
    }
    contract.selection = selection;
    contract.inputEncoding = *inputEncoding;
    contract.outputEncoding = *outputEncoding;
    contract.pluginInstanceId = selected.plugin_instance_id();
    return contract;
}

void WriteTaskReport(std::string_view requestId, const TaskReport& report, rpc::task::DeliveryOutcome* output)
{
    output->Clear();

    output->set_request_id(std::string(requestId));
    if (const auto* success = std::get_if<TaskDelivered>(&report.value)) {
        auto* delivered = output->mutable_delivered();
        auto* target = delivered->mutable_target();
        target->set_plugin_id(success->receipt.target.pluginId);
        target->set_exact_version(success->receipt.target.version);
        target->set_operation(success->receipt.operation);
        delivered->set_encoding(WritePayloadEncoding(success->encoding));
        delivered->set_length(success->size);
        delivered->set_plugin_instance_id(success->receipt.pluginInstanceId);
        delivered->set_message(LimitMessage(report.message));
        return;
    }
    WriteExecutionError(std::get<ExecutionFailure>(report.value), report.message, output->mutable_error());
}

TaskReportReadResult ReadTaskReport(
    const rpc::task::DeliveryOutcome& input, std::string_view requestId, const PluginSelection& selected,
    std::optional<PayloadEncoding> expectedOutputEncoding
)
{
    if (input.request_id() != requestId) {
        return std::string("交付报告的版本或调用关联不一致");
    }
    if (input.has_error()) {
        ExecutionFailure failure;
        std::string message;
        if (!ReadExecutionError(input.error(), failure, message)) {
            return std::string("交付报告的错误码、执行事实或诊断长度非法");
        }
        return TaskReport{std::move(failure), std::move(message)};
    }
    if (!input.has_delivered()) {
        return std::string("交付报告缺少明确结果分支");
    }
    const auto& delivered = input.delivered();
    const auto resultEncoding = ReadPayloadEncoding(delivered.encoding());
    if (!resultEncoding || (expectedOutputEncoding && *resultEncoding != *expectedOutputEncoding) ||
        !MatchesTarget(delivered.target(), selected) || !IsValidUuid(delivered.plugin_instance_id()) ||
        delivered.length() > std::numeric_limits<std::size_t>::max() || delivered.message().size() > kMaxMessageBytes) {
        return std::string("交付报告的输出、实际实例或长度非法");
    }
    return TaskReport{
        TaskDelivered{
            *resultEncoding,
            static_cast<std::size_t>(delivered.length()),
            {selected.release, selected.operation, delivered.plugin_instance_id()}
        },
        delivered.message()
    };
}

}  // namespace dcp::protocol

#include "AbiPlugin.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

#include <dcp/plugin/Input.h>
#include <dcp/plugin/Workflow.h>
#include <nlohmann/json.hpp>

#include "PluginAbiLibrary.h"
#include "plugins/framework/execution/ChildCallSession.h"
#include "plugins/framework/execution/HostedExecution.h"
#include "plugins/framework/execution/PluginShutdown.h"
#include "plugins/framework/input/InputSnapshotWriter.h"

namespace dcp::plugin {
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using execution_contract::ExecutionCode;
using nlohmann::json;

/** @brief 先归还缓冲，再释放实例及动态库。 */
struct Output
{
    std::shared_ptr<AbiPluginInstance> instance;
    dcp_plugin_buffer buffer{};
    ~Output()
    {
        if (buffer.release) {
            buffer.release(buffer.owner);
        }
    }
};

struct Input
{
    std::shared_ptr<AbiPluginInstance> instance;
    dcp_plugin_input native{};
    std::string_view view;

    ~Input()
    {
        if (native.owner) {
            instance->api.close_input(native.owner);
        }
    }

    static void Release(void* raw) noexcept { delete static_cast<Input*>(raw); }
};

PayloadEncoding Encoding(std::string_view value)
{
    if (value == "json") {
        return PayloadEncoding::kJson;
    }
    if (value == "cbor") {
        return PayloadEncoding::kCbor;
    }
    if (value == "protobuf") {
        return PayloadEncoding::kProtobuf;
    }
    if (value == "binary") {
        return PayloadEncoding::kBinary;
    }
    throw std::invalid_argument("插件描述包含未知正文编码");
}

uint32_t AbiEncoding(PayloadEncoding encoding)
{
    switch (encoding) {
        case PayloadEncoding::kJson:
            return DCP_PLUGIN_JSON;
        case PayloadEncoding::kCbor:
            return DCP_PLUGIN_CBOR;
        case PayloadEncoding::kProtobuf:
            return DCP_PLUGIN_PROTOBUF;
        case PayloadEncoding::kBinary:
            return DCP_PLUGIN_BINARY;
        default:
            throw std::invalid_argument("调用缺少选定输出编码");
    }
}

PluginContract Contract(const json& description)
{
    PluginContract contract;
    contract.release = {description.at("plugin_id"), description.at("version")};
    for (const auto& operation : description.at("operations")) {
        const auto input = Encoding(operation.at("input_encoding").get<std::string>());
        const auto output = Encoding(operation.at("output_encoding").get<std::string>());
        std::vector<PayloadEncoding> supported;
        for (const auto& encoding : operation.at("output_encodings")) {
            supported.push_back(Encoding(encoding.get<std::string>()));
        }
        contract.operations.emplace_back(operation.at("name"), input, output, std::move(supported));
    }
    return contract;
}

PluginPublishedLimits Limits(const json& limits)
{
    return {
        limits.at("max_running"), limits.at("max_queued"), limits.at("max_queued_size"), limits.at("max_input_size"),
        limits.at("max_result_size")
    };
}

ExecutionCode FailureCode(int32_t status, const PluginExecutionContext& context, const PluginShutdown& shutdown)
{
    switch (status) {
        case DCP_PLUGIN_INVALID_INPUT:
            return ExecutionCode::kInvalidArgument;
        case DCP_PLUGIN_FAILED:
            return ExecutionCode::kExecutionFailed;
        case DCP_PLUGIN_UNAVAILABLE:
            return ExecutionCode::kUnavailable;
        case DCP_PLUGIN_STOPPED:
            if (Clock::now() >= context.deadline) {
                return ExecutionCode::kTimeout;
            }
            return shutdown.Deadline() != Clock::time_point::max() ? ExecutionCode::kStopping
                                                                   : ExecutionCode::kCancelled;
        default:
            return ExecutionCode::kInternal;
    }
}

uint32_t ChildCode(ExecutionCode code)
{
    switch (code) {
        case ExecutionCode::kSucceeded:
            return DCP_PLUGIN_CHILD_SUCCEEDED;
        case ExecutionCode::kInvalidArgument:
            return DCP_PLUGIN_CHILD_INVALID_ARGUMENT;
        case ExecutionCode::kNotFound:
            return DCP_PLUGIN_CHILD_NOT_FOUND;
        case ExecutionCode::kUnavailable:
            return DCP_PLUGIN_CHILD_UNAVAILABLE;
        case ExecutionCode::kExecutionFailed:
            return DCP_PLUGIN_CHILD_FAILED;
        case ExecutionCode::kTimeout:
            return DCP_PLUGIN_CHILD_TIMEOUT;
        case ExecutionCode::kTransportFailure:
            return DCP_PLUGIN_CHILD_TRANSPORT_FAILURE;
        case ExecutionCode::kInstanceMismatch:
            return DCP_PLUGIN_CHILD_INSTANCE_MISMATCH;
        case ExecutionCode::kInternal:
            return DCP_PLUGIN_CHILD_INTERNAL;
        case ExecutionCode::kCancelled:
            return DCP_PLUGIN_CHILD_CANCELLED;
        case ExecutionCode::kStopping:
            return DCP_PLUGIN_CHILD_STOPPING;
        case ExecutionCode::kNotDispatched:
            return DCP_PLUGIN_CHILD_NOT_DISPATCHED;
    }
    return DCP_PLUGIN_CHILD_INTERNAL;
}

struct AbiCall
{
    AbiMessage message;
    const ExecutionRequest& request;
    const PluginExecutionContext& context;
    HostedInput& invocation;
    std::exception_ptr interrupted;
    bool callingChildren = false;

    static int32_t Progress(void* user, const dcp_plugin_progress* progress) noexcept
    {
        try {
            if (!progress || progress->completed > std::numeric_limits<std::size_t>::max() ||
                progress->total > std::numeric_limits<std::size_t>::max()) {
                return DCP_PLUGIN_INVALID_INPUT;
            }
            static_cast<AbiCall*>(user)->context.ReportProgress(
                {std::string(View(progress->stage)), progress->completed, progress->total}
            );
            return DCP_PLUGIN_OK;
        } catch (...) {
            return DCP_PLUGIN_INVALID_INPUT;
        }
    }

    static dcp_plugin_child_result ChildResult(const execution_contract::ExecutionOutcome& outcome)
    {
        dcp_plugin_child_result result{};
        result.code = ChildCode(outcome.Code());
        result.message = Borrow(outcome.message);
        if (const auto* success = std::get_if<execution_contract::ExecutionSuccess>(&outcome.value)) {
            result.encoding = AbiEncoding(success->resultEncoding);
            result.output = Borrow(success->resultData);
            result.plugin_id = Borrow(success->receipt.target.pluginId);
            result.version = Borrow(success->receipt.target.version);
            result.operation = Borrow(success->receipt.operation);
            result.instance_id = Borrow(success->receipt.pluginInstanceId);
            return result;
        }
        const auto& failure = std::get<execution_contract::ExecutionFailure>(outcome.value);
        if (outcome.WasNotStarted()) {
            result.flags |= DCP_PLUGIN_CHILD_NOT_STARTED;
        }
        if (outcome.ExecutionMayContinue()) {
            result.flags |= DCP_PLUGIN_CHILD_MAY_CONTINUE;
        }
        if (failure.externalCode) {
            result.flags |= DCP_PLUGIN_CHILD_HAS_EXTERNAL_CODE;
            result.external_code = *failure.externalCode;
        }
        result.diagnostics = Borrow(failure.diagnostics);
        return result;
    }

    static int32_t Invoke(void* user, const dcp_plugin_children* children) noexcept
    {
        auto& self = *static_cast<AbiCall*>(user);
        if (self.interrupted) {
            return DCP_PLUGIN_STOPPED;
        }
        constexpr uint64_t kMaxChildItems = 65536;
        if (!children || self.callingChildren || !children->prepare || !children->consume ||
            children->count > kMaxChildItems || children->window == 0 ||
            children->on_failure > DCP_PLUGIN_STOP_PENDING) {
            return DCP_PLUGIN_INVALID_INPUT;
        }
        self.callingChildren = true;
        const auto complete = [&self](int32_t status) {
            self.callingChildren = false;
            return status;
        };
        try {
            std::vector<bool> notified(children->count);
            bool consumeFailed = false;
            const auto policy = children->on_failure == DCP_PLUGIN_COLLECT_ALL ? CallFailurePolicy::kCollectAll
                                                                               : CallFailurePolicy::kStopPending;
            const auto outcomes =
                self.context.ForPlugin(View(children->plugin_id))
                    .Call(
                        View(children->operation), children->count,
                        [children](std::size_t index) -> CallResult<std::string> {
                            dcp_plugin_bytes input{};
                            if (children->prepare(children->user, index, &input) != DCP_PLUGIN_OK) {
                                return CallFailure{ExecutionCode::kInvalidArgument, "插件子调用没有提供输入", {}};
                            }
                            return std::string(View(input));
                        },
                        [children, &notified](
                            std::size_t index, execution_contract::ExecutionOutcome&& outcome
                        ) -> std::optional<CallFailure> {
                            notified[index] = true;
                            const auto result = ChildResult(outcome);
                            if (children->consume(children->user, index, &result) != DCP_PLUGIN_OK) {
                                return CallFailure{ExecutionCode::kExecutionFailed, "插件子调用消费失败", {}};
                            }
                            return std::nullopt;
                        },
                        {children->window, policy}
                    );
            for (std::size_t index = 0; index < outcomes.size(); ++index) {
                if (notified[index]) {
                    continue;
                }
                dcp_plugin_child_result result{};
                result.code = DCP_PLUGIN_CHILD_NOT_DISPATCHED;
                result.flags = DCP_PLUGIN_CHILD_NOT_STARTED;
                if (const auto* failure = std::get_if<CallFailure>(&outcomes[index])) {
                    result.code = ChildCode(failure->code);
                    result.message = Borrow(failure->message);
                    result.diagnostics = Borrow(failure->diagnostics);
                    if (failure->externalCode) {
                        result.flags |= DCP_PLUGIN_CHILD_HAS_EXTERNAL_CODE;
                        result.external_code = *failure->externalCode;
                    }
                    if (failure->executionMayContinue) {
                        result.flags = (result.flags & ~DCP_PLUGIN_CHILD_NOT_STARTED) | DCP_PLUGIN_CHILD_MAY_CONTINUE;
                    }
                }
                if (children->consume(children->user, index, &result) != DCP_PLUGIN_OK) {
                    return complete(DCP_PLUGIN_FAILED);
                }
            }
            return complete(consumeFailed ? DCP_PLUGIN_FAILED : DCP_PLUGIN_OK);
        } catch (const ExecutionInterrupted&) {
            self.interrupted = std::current_exception();
            return complete(DCP_PLUGIN_STOPPED);
        } catch (const std::invalid_argument&) {
            return complete(DCP_PLUGIN_INVALID_INPUT);
        } catch (...) {
            return complete(DCP_PLUGIN_INTERNAL);
        }
    }
};

class AbiPlugin final : public Plugin
{
public:
    AbiPlugin(std::shared_ptr<AbiPluginInstance> instance, const json& description, fs::path snapshotPath)
        : Plugin(plugin::Contract(description), description.at("display_name"), Limits(description.at("limits")))
        , m_instance(std::move(instance))
        , m_snapshotPath(std::move(snapshotPath))
    {
    }

    bool InitializeResources(const PluginExecutionConfig& config, std::string& error) override
    {
        AbiMessage message;
        if (m_instance->api.initialize(m_instance->handle, config.maxActiveExecutions, AbiMessage::Emit, &message) !=
                DCP_PLUGIN_OK ||
            message.invalid) {
            error = std::move(message.text);
            return false;
        }
        if (!m_snapshotPath.empty()) {
            m_snapshot = std::make_unique<InputSnapshotWriter>(m_snapshotPath);
        }
        return true;
    }

    bool DrainResourcesUntil(Clock::time_point deadline) override
    {
        const auto remaining = std::max(deadline - Clock::now(), Clock::duration::zero());
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count();
        const auto drained = m_instance->api.drain(m_instance->handle, static_cast<uint64_t>(ns)) == DCP_PLUGIN_OK;
        return (!m_snapshot || m_snapshot->Drain(deadline)) && drained;
    }

    payload::PayloadReceiver BeginNativeInput(std::size_t length) const
    {
        auto input = OpenInput(length, DCP_PLUGIN_INPUT_STREAM);
        return payload::PayloadReceiver::BeginExternal(
            length, {payload::Payload::MemoryOwner(input.release(), Input::Release),
                     [](void* raw, std::string_view bytes) {
                         auto& owner = *static_cast<Input*>(raw);
                         if (!owner.native.append) {
                             const auto offset = owner.view.size();
                             if (!bytes.empty()) {
                                 std::memcpy(owner.native.data + offset, bytes.data(), bytes.size());
                             }
                             if (owner.native.data) {
                                 owner.view = std::string_view(owner.native.data, offset + bytes.size());
                             }
                             return true;
                         }
                         dcp_plugin_bytes view{};
                         if (owner.native.append(owner.native.owner, Borrow(bytes), &view) != DCP_PLUGIN_OK) {
                             return false;
                         }
                         owner.view = View(view);
                         return true;
                     },
                     [](void* raw) { return static_cast<Input*>(raw)->view; }}
        );
    }

    std::optional<storage::FileFailure> RestoreNativeInput(payload::Payload& payload) const
    {
        const auto size = payload.ByteSize();
        auto input = OpenInput(size, DCP_PLUGIN_INPUT_RESTORE);
        auto* bytes = input->native.data;
        if (!bytes) {
            return storage::FileFailure{storage::FileCode::kCapacity, "无法分配插件原生输入缓冲"};
        }
        std::string error;
        for (std::size_t offset = 0; offset < size;) {
            const auto count = std::min(payload::kChunkBytes, size - offset);
            std::size_t read = 0;
            if (!payload.Read(offset, bytes + offset, count, read, error) || read != count) {
                return storage::FileFailure{storage::FileCode::kStorageError, "恢复插件原生输入失败：" + error};
            }
            offset += count;
        }
        payload = payload::Payload::AdoptMemory(
            std::string_view(bytes, size), payload::Payload::MemoryOwner(input.release(), Input::Release)
        );
        return std::nullopt;
    }

    ExecutorOutcome Execute(const ExecutionRequest&, const PluginExecutionContext&) override
    {
        return ExecutorOutcome::Failed(ExecutionCode::kInternal, "ABI 执行端口未装配");
    }

    RuntimeOutcome ExecuteHosted(
        const ExecutionRequest& request, const PluginExecutionContext& context, HostedInput& invocation
    )
    {
        AbiCall state{{}, request, context, invocation, {}};
        state.message.request = &request;
        state.message.context = &context;
        if (context.StopRequested() || Clock::now() >= context.deadline) {
            return ExecutorOutcome::Rejected(
                FailureCode(DCP_PLUGIN_STOPPED, context, invocation.shutdown), "插件调用前已停止"
            );
        }
        const auto* native = invocation.native ? &*invocation.native : nullptr;
        const auto* input = native ? static_cast<const Input*>(native->BorrowOwner(Input::Release)) : nullptr;
        if (native && (!input || input->instance != m_instance)) {
            return ExecutorOutcome::Failed(ExecutionCode::kInternal, "任务输入属于另一插件代次");
        }
        const auto raw = native ? native->MemoryBytes() : std::string_view(request.Input());
        if (m_snapshot) {
            static_cast<void>(InputSnapshotAccess::Submit(*m_snapshot, request.requestId, raw, invocation.encoding));
        }
        const dcp_plugin_workflow workflow{
            Borrow(request.requestId), Borrow(context.TaskId()), Borrow(context.RootTaskId()), AbiCall::Invoke,
            AbiCall::Progress
        };
        const dcp_plugin_call call{
            sizeof(dcp_plugin_call),
            AbiEncoding(request.selectedOutputEncoding),
            Borrow(request.operation),
            Borrow(raw),
            context.maxResultSize,
            context.allowedThreads,
            &state,
            [](void* user) -> int32_t {
                const auto& state = *static_cast<AbiCall*>(user);
                try {
                    return state.interrupted || Clock::now() >= state.context.deadline || state.context.StopRequested();
                } catch (...) {
                    return 1;
                }
            },
            [](void* user) {
                auto& call = *static_cast<AbiCall*>(user);
                call.invocation.native.reset();
                call.request.ReleaseInput();
            },
            [](void* user, uint32_t kind, dcp_plugin_bytes bytes) {
                AbiMessage::Emit(&static_cast<AbiCall*>(user)->message, kind, bytes);
            },
            [](void* user, int32_t code) { static_cast<AbiCall*>(user)->message.externalCode = code; },
            input ? input->native.owner : nullptr,
            &workflow
        };
        auto output = std::make_unique<Output>();
        output->instance = m_instance;
        const auto status = m_instance->api.execute(m_instance->handle, &call, &output->buffer);
        if (state.interrupted) {
            std::rethrow_exception(state.interrupted);
        }
        if (state.message.invalid || (output->buffer.owner && !output->buffer.release) ||
            (output->buffer.bytes.size != 0 && (!output->buffer.release || !output->buffer.bytes.data))) {
            return ExecutorOutcome::Failed(ExecutionCode::kInternal, "插件返回无效 ABI 结果");
        }
        if (status != DCP_PLUGIN_OK) {
            return ExecutorOutcome::Failed(
                FailureCode(status, context, invocation.shutdown), std::move(state.message.text),
                std::move(state.message.diagnostics), state.message.externalCode
            );
        }
        if (output->buffer.bytes.size > context.maxResultSize) {
            return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "插件结果超过本次调用额度");
        }
        if (!output->buffer.release) {
            return ExecutorOutcome::Succeeded({}, std::move(state.message.text));
        }
        const auto bytes = View(output->buffer.bytes);
        payload::Payload::MemoryOwner owner(output.release(), [](void* raw) noexcept {
            delete static_cast<Output*>(raw);
        });
        return {payload::Payload::AdoptMemory(bytes, std::move(owner)), std::move(state.message.text)};
    }

private:
    std::unique_ptr<Input> OpenInput(std::size_t length, uint32_t mode) const
    {
        auto input = std::make_unique<Input>();
        input->instance = m_instance;
        if (m_instance->api.open_input(length, mode, &input->native) != DCP_PLUGIN_OK || !input->native.owner ||
            (length != 0 && !input->native.data && (mode == DCP_PLUGIN_INPUT_RESTORE || !input->native.append))) {
            throw std::bad_alloc();
        }
        return input;
    }

    std::shared_ptr<AbiPluginInstance> m_instance;
    fs::path m_snapshotPath;
    std::unique_ptr<InputSnapshotWriter> m_snapshot;
};

}  // namespace

std::unique_ptr<Plugin> CreateAbiPlugin(
    std::shared_ptr<AbiPluginInstance> instance, const json& description, fs::path snapshot
)
{
    return std::make_unique<AbiPlugin>(std::move(instance), description, std::move(snapshot));
}

std::shared_ptr<const HostedExecution> MakeAbiExecutionPorts(bool native)
{
    auto ports = std::make_shared<HostedExecution>();
    ports->execute = [](Plugin& plugin, const ExecutionRequest& request, const PluginExecutionContext& context,
                        HostedInput& input) {
        return static_cast<AbiPlugin&>(plugin).ExecuteHosted(request, context, input);
    };
    if (native) {
        ports->beginInput = [](const Plugin& plugin, std::size_t size) {
            return static_cast<const AbiPlugin&>(plugin).BeginNativeInput(size);
        };
        ports->restoreInput = [](const Plugin& plugin, payload::Payload& input) {
            return static_cast<const AbiPlugin&>(plugin).RestoreNativeInput(input);
        };
    }
    return ports;
}

}  // namespace dcp::plugin

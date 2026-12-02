#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <dcp/plugin/Abi.h>
#include <dcp/plugin/Input.h>
#include <dcp/plugin/Process.h>
#include <dlfcn.h>
#include <gflags/gflags.h>
#include <nlohmann/json.hpp>

#include "plugins/framework/api/ExecutorOutcome.h"
#include "plugins/framework/execution/PluginNativeInput.h"

DEFINE_string(package, "", "插件包目录，其中必须包含 plugin.json");

namespace dcp::plugin {
struct AbiInputAccess
{
    static const payload::Payload* Read(const ExecutionRequest& request) noexcept
    {
        return static_cast<const payload::Payload*>(request.m_nativeInput.get());
    }
};
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using execution_contract::ExecutionCode;
using nlohmann::json;

dcp_plugin_bytes Borrow(std::string_view text)
{
    return {text.data(), text.size()};
}

std::string_view View(dcp_plugin_bytes text)
{
    if (text.size == 0) {
        return {};
    }
    if (!text.data || text.size > std::numeric_limits<std::size_t>::max()) {
        throw std::invalid_argument("插件返回无效的 ABI 字节范围");
    }
    return {text.data, static_cast<std::size_t>(text.size)};
}

struct Message
{
    std::string text;
    std::string diagnostics;
    std::optional<int> externalCode;
    bool invalid = false;
    const ExecutionRequest* request = nullptr;
    const PluginExecutionContext* context = nullptr;

    void Log(PluginLogLevel level, std::string_view bytes) const
    {
        LogPlugin(level, [&] {
            return request && context ? std::format(
                                            "{} request_id={} task_id={} root_task_id={}", bytes, request->requestId,
                                            context->TaskId(), context->RootTaskId()
                                        )
                                      : std::string(bytes);
        });
    }

    static void Emit(void* user, uint32_t kind, dcp_plugin_bytes value) noexcept
    {
        auto& self = *static_cast<Message*>(user);
        try {
            const auto bytes = View(value).substr(0, 64 * 1024);
            switch (kind) {
                case DCP_PLUGIN_MESSAGE:
                    self.text.assign(bytes);
                    break;
                case DCP_PLUGIN_DIAGNOSTICS:
                    self.diagnostics.assign(bytes);
                    break;
                case DCP_PLUGIN_LOG_INFO:
                    self.Log(PluginLogLevel::kInfo, bytes);
                    break;
                case DCP_PLUGIN_LOG_WARNING:
                    self.Log(PluginLogLevel::kWarning, bytes);
                    break;
                case DCP_PLUGIN_LOG_ERROR:
                    self.Log(PluginLogLevel::kError, bytes);
                    break;
                default:
                    self.invalid = true;
                    break;
            }
        } catch (...) {
            self.invalid = true;
        }
    }
};

struct Instance
{
    std::shared_ptr<void> library;
    dcp_plugin_api api{};
    dcp_plugin_instance* handle = nullptr;

    ~Instance()
    {
        if (handle) {
            api.destroy(handle);
        }
    }
};

/** @brief 先归还缓冲，再释放实例及动态库。 */
struct Output
{
    std::shared_ptr<Instance> instance;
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
    std::shared_ptr<Instance> instance;
    void* handle = nullptr;

    ~Input()
    {
        if (handle) {
            instance->api.destroy_input(handle);
        }
    }

    static void Release(void* raw) noexcept { delete static_cast<Input*>(raw); }
};

std::shared_ptr<Instance> Load(const fs::path& path, const std::string& configuration)
{
    auto instance = std::make_shared<Instance>();
    void* library = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        throw std::runtime_error("无法加载插件：" + std::string(dlerror()));
    }
    instance->library = std::shared_ptr<void>(library, [](void* handle) { dlclose(handle); });
    const auto entry = reinterpret_cast<dcp_plugin_entry_fn>(dlsym(library, "dcp_plugin_entry_v1"));
    auto& api = instance->api;
    api.struct_size = sizeof(api);
    if (!entry || entry(&api) != DCP_PLUGIN_OK || api.struct_size < sizeof(api) || !api.create || !api.describe ||
        !api.initialize || !api.execute || !api.drain || !api.destroy) {
        throw std::invalid_argument("插件缺少兼容的 ABI v1 函数表");
    }
    const auto inputFunctions =
        static_cast<int>(api.begin_input != nullptr) + static_cast<int>(api.append_input != nullptr) +
        static_cast<int>(api.view_input != nullptr) + static_cast<int>(api.destroy_input != nullptr) +
        static_cast<int>(api.resize_input != nullptr);
    if (inputFunctions != 0 && inputFunctions != 5) {
        throw std::invalid_argument("插件提供了不完整的 ABI 输入函数表");
    }
    Message message;
    if (api.create(Borrow(configuration), &instance->handle, Message::Emit, &message) != DCP_PLUGIN_OK ||
        !instance->handle || message.invalid) {
        throw std::runtime_error("插件实例创建失败：" + message.text);
    }
    return instance;
}

json Describe(const Instance& instance)
{
    Message message;
    if (instance.api.describe(instance.handle, Message::Emit, &message) != DCP_PLUGIN_OK || message.invalid) {
        throw std::invalid_argument("插件发布描述失败：" + message.text);
    }
    return json::parse(message.text);
}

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

ExecutionCode FailureCode(int32_t status, const PluginExecutionContext& context)
{
    switch (status) {
        case DCP_PLUGIN_INVALID_INPUT:
            return ExecutionCode::kInvalidArgument;
        case DCP_PLUGIN_FAILED:
            return ExecutionCode::kExecutionFailed;
        case DCP_PLUGIN_UNAVAILABLE:
            return ExecutionCode::kUnavailable;
        case DCP_PLUGIN_STOPPED:
            return Clock::now() >= context.deadline ? ExecutionCode::kTimeout : ExecutionCode::kCancelled;
        default:
            return ExecutionCode::kInternal;
    }
}

class AbiPlugin final : public Plugin, public PluginNativeInput
{
public:
    AbiPlugin(std::shared_ptr<Instance> instance, const json& description, fs::path snapshotPath)
        : Plugin(plugin::Contract(description), description.at("display_name"), Limits(description.at("limits")))
        , m_instance(std::move(instance))
        , m_snapshotPath(std::move(snapshotPath))
    {
    }

    bool InitializeResources(const PluginExecutionConfig& config, std::string& error) override
    {
        Message message;
        if (m_instance->api.initialize(m_instance->handle, config.maxActiveExecutions, Message::Emit, &message) !=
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

    bool HasNativeInput() const noexcept override { return m_instance->api.begin_input != nullptr; }

    payload::PayloadReceiver BeginNativeInput(std::size_t length) const override
    {
        auto input = OpenInput(length);
        return payload::PayloadReceiver::BeginExternal(
            length, {payload::Payload::MemoryOwner(input.release(), Input::Release),
                     [](void* raw, std::string_view bytes) {
                         const auto& owner = *static_cast<Input*>(raw);
                         return owner.instance->api.append_input(owner.handle, Borrow(bytes)) == DCP_PLUGIN_OK;
                     },
                     [](void* raw) {
                         const auto& owner = *static_cast<Input*>(raw);
                         return View(owner.instance->api.view_input(owner.handle));
                     }}
        );
    }

    std::optional<storage::FileFailure> RestoreNativeInput(payload::Payload& payload) const override
    {
        const auto size = payload.ByteSize();
        auto input = OpenInput(size);
        auto* bytes = input->instance->api.resize_input(input->handle, size);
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

    ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) override
    {
        struct Call
        {
            Message message;
            const ExecutionRequest& request;
            const PluginExecutionContext& context;
        };
        Call state{{}, request, context};
        state.message.request = &request;
        state.message.context = &context;
        if (context.StopRequested() || Clock::now() >= context.deadline) {
            return ExecutorOutcome::Rejected(FailureCode(DCP_PLUGIN_STOPPED, context), "插件调用前已停止");
        }
        if (m_snapshot) {
            static_cast<void>(m_snapshot->TrySubmit(request.requestId, request.Input(), PayloadEncoding::kJson));
        }
        const auto* native = AbiInputAccess::Read(request);
        const auto* input = native ? static_cast<const Input*>(native->BorrowOwner(Input::Release)) : nullptr;
        if (native && (!input || input->instance != m_instance)) {
            return ExecutorOutcome::Failed(ExecutionCode::kInternal, "任务输入属于另一插件代次");
        }
        const auto raw = native ? native->MemoryBytes() : std::string_view(request.Input());
        const dcp_plugin_call call{
            sizeof(dcp_plugin_call),
            AbiEncoding(request.selectedOutputEncoding),
            Borrow(request.operation),
            Borrow(raw),
            context.maxResultSize,
            context.allowedThreads,
            &state,
            [](void* user) -> int32_t {
                const auto& ctx = static_cast<Call*>(user)->context;
                try {
                    return Clock::now() >= ctx.deadline || ctx.StopRequested();
                } catch (...) {
                    return 1;
                }
            },
            [](void* user) { static_cast<Call*>(user)->request.ReleaseInput(); },
            [](void* user, uint32_t kind, dcp_plugin_bytes bytes) {
                Message::Emit(&static_cast<Call*>(user)->message, kind, bytes);
            },
            [](void* user, int32_t code) { static_cast<Call*>(user)->message.externalCode = code; },
            input ? input->handle : nullptr
        };
        auto output = std::make_unique<Output>();
        output->instance = m_instance;
        const auto status = m_instance->api.execute(m_instance->handle, &call, &output->buffer);
        if (state.message.invalid || (output->buffer.bytes.size != 0 && !output->buffer.release)) {
            return ExecutorOutcome::Failed(ExecutionCode::kInternal, "插件返回无效 ABI 结果");
        }
        if (status != DCP_PLUGIN_OK) {
            return ExecutorOutcome::Failed(
                FailureCode(status, context), std::move(state.message.text), std::move(state.message.diagnostics),
                state.message.externalCode
            );
        }
        if (output->buffer.bytes.size > context.maxResultSize) {
            return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "插件结果超过本次调用额度");
        }
        if (!output->buffer.release) {
            return ExecutorOutcome::Succeeded({}, std::move(state.message.text));
        }
        const auto bytes = View(output->buffer.bytes);
        ExecutorSuccess::BufferOwner owner(output.release(), [](void* raw) noexcept {
            delete static_cast<Output*>(raw);
        });
        return {ExecutorBufferAccess::Adopt(bytes, std::move(owner)), std::move(state.message.text)};
    }

private:
    std::unique_ptr<Input> OpenInput(std::size_t length) const
    {
        auto input = std::make_unique<Input>();
        input->instance = m_instance;
        input->handle = m_instance->api.begin_input(length);
        if (!input->handle) {
            throw std::bad_alloc();
        }
        return input;
    }

    std::shared_ptr<Instance> m_instance;
    fs::path m_snapshotPath;
    std::unique_ptr<InputSnapshotWriter> m_snapshot;
};

json ReadManifest(const fs::path& path)
{
    std::ifstream stream(path);
    if (!stream) {
        throw std::invalid_argument("无法读取插件清单：" + path.string());
    }
    return json::parse(stream);
}

int Run(PluginCommand& command)
{
    std::unique_ptr<PluginConfig> config;
    if (!command.config.empty()) {
        command.descriptionInputs.push_back(fs::absolute(command.config).lexically_normal().string());
        config = std::make_unique<PluginConfig>(command.config);
    }
    const auto packageArg =
        FLAGS_package.empty() && config && config->Contains("package") ? config->ReadString("package") : FLAGS_package;
    if (packageArg.empty()) {
        throw std::invalid_argument("必须指定插件包目录");
    }
    const auto package = fs::canonical(packageArg);
    const auto manifestPath = package / "plugin.json";
    command.descriptionInputs.push_back(manifestPath.string());
    const auto manifest = ReadManifest(manifestPath);
    if (manifest.at("abi") != 1 || manifest.at("arch") != DCP_ABI_MACHINE) {
        throw std::invalid_argument("插件清单 ABI 或架构不匹配");
    }
    const auto component = manifest.at("component").get<std::string>();
    const auto isModel = component == "model";
    if (component == "acoustic" && config && command.mode == PluginCommandMode::kInspect) {
        throw std::invalid_argument("inspect 描述编译发布，不接受实例 config");
    }
    const auto library = fs::canonical(package / manifest.at("library").get<std::string>());
    const auto relative = library.lexically_relative(package);
    if (relative.empty() || *relative.begin() == ".." || !fs::is_regular_file(library)) {
        throw std::invalid_argument("插件库必须是插件包目录内的常规文件");
    }
    command.descriptionInputs.push_back(library.string());
    if (!config && command.mode != PluginCommandMode::kInspect) {
        throw std::invalid_argument("必须通过 config 指定实例 YAML");
    }
    PluginLaunchOptions launch;
    json business = json::object();
    fs::path modelDirectory;
    if (config) {
        const auto verify = command.mode == PluginCommandMode::kVerify;
        const auto inspect = command.mode == PluginCommandMode::kInspect;
        if (!inspect && (!verify || isModel)) {
            launch = ReadPluginLaunchOptions(
                *config, component, isModel ? PluginInstanceFields::kOptional : PluginInstanceFields::kRequired
            );
            if (component == "acoustic" && config->Contains("enabled_operations")) {
                throw std::invalid_argument("FastAcoustic 的操作和输入/结果额度固定在代码，不接受实例覆盖");
            }
        }
        if (!inspect && config->Contains("max_running")) {
            const auto limit = config->ReadInteger("max_running");
            if (limit <= 0) {
                throw std::invalid_argument("max_running 必须为正整数");
            }
            launch.maxRunning = static_cast<std::size_t>(limit);
            if (component == "acoustic") {
                business["max_running"] = limit;
            }
        }
        if (isModel) {
            modelDirectory = config->ReadString("model_dir");
            if (modelDirectory.empty()) {
                throw std::invalid_argument("model_dir 必须指定实际模型包目录");
            }
            business["model_dir"] = modelDirectory.string();
            command.descriptionInputs.push_back(
                fs::absolute(modelDirectory / "model_info.json").lexically_normal().string()
            );
            launch.adapter = "model";
            launch.executionTimeout = std::chrono::minutes(30);
            if (command.mode != PluginCommandMode::kInspect && config->Contains("execution_timeout")) {
                const auto seconds = config->ReadInteger("execution_timeout");
                if (seconds <= 0 || seconds > std::numeric_limits<int>::max() / 1000) {
                    throw std::invalid_argument("execution_timeout 必须为 1 至 2147483 的整数秒数");
                }
                launch.executionTimeout = std::chrono::seconds(seconds);
            }
        }
    }
    if (isModel && !config) {
        throw std::invalid_argument("Model 必须通过 config 指定实例 YAML");
    }
    const auto configuration = business.dump();
    auto instance = Load(library, configuration);
    const auto declaration = Describe(*instance);
    auto description = declaration;
    if (isModel) {
        command.TrackIdentityInput();
        const auto type = description.at("function_type").get<std::string>();
        if (!IsValidModelFunctionType(type)) {
            throw std::invalid_argument("model_info.json function_type 非法");
        }
        if (!IsValidPluginVersion(description.at("version").get<std::string>())) {
            throw std::invalid_argument("model_info.json 模型版本必须为合法语义版本");
        }
        std::string error;
        const auto identity = FindModelIdentity(type, description.at("external_name").get<std::string>(), error);
        if (!identity) {
            throw std::invalid_argument(std::move(error));
        }
        if (description.contains("declared_id") &&
            MakeModelPluginId(type, description.at("declared_id").get<std::string>()) != identity->pluginId) {
            throw std::invalid_argument("Model 包可选 id 与自动匹配的目录组合身份不一致");
        }
        description.erase("declared_id");
        description["plugin_id"] = identity->pluginId;
        description["display_name"] = identity->displayName;
        description["model_id"] = identity->modelId;
    } else if (command.mode != PluginCommandMode::kInspect) {
        command.TrackIdentityInput();
        std::string error;
        const auto name = FindBuiltinDisplayName(description.at("plugin_id").get<std::string>(), error);
        if (!name) {
            throw std::invalid_argument(std::move(error));
        }
        description["display_name"] = *name;
    }
    if (command.mode == PluginCommandMode::kInspect) {
        AddPluginRuntimeCompatibility(description);
        std::cout << description.dump() << '\n';
        return 0;
    }
    launch.allowedThreads = component == "acoustic" ? Limits(description.at("limits")).maxActiveExecutions : 1;
    launch.descriptionInputs = {manifestPath, library};
    if (isModel) {
        launch.descriptionInputs.push_back(modelDirectory / "model_info.json");
    }
    const auto snapshot = component == "acoustic" && command.mode == PluginCommandMode::kServe
                              ? PluginDataDirectory(launch) / "input_snapshots"
                              : fs::path{};
    if (command.mode == PluginCommandMode::kServe) {
        return RunPluginProcess(
            std::move(launch),
            [library, configuration, declaration, description, snapshot,
             prepared = std::move(instance)](std::string&) mutable {
                auto instance = std::exchange(prepared, {});
                if (!instance) {
                    instance = Load(library, configuration);
                    if (Describe(*instance) != declaration) {
                        throw std::invalid_argument("插件发布声明变化，需要重新接纳实例");
                    }
                }
                return std::make_unique<AbiPlugin>(std::move(instance), description, snapshot);
            },
            &command
        );
    }
    AbiPlugin plugin(std::move(instance), description, {});
    if (command.mode == PluginCommandMode::kDescribeConfig) {
        auto effective = DescribePluginConfiguration(
            plugin, launch, isModel ? PluginInstanceFields::kOptional : PluginInstanceFields::kRequired
        );
        if (isModel) {
            effective["model_dir"] = fs::absolute(modelDirectory).lexically_normal().string();
        }
        std::cout << effective.dump() << '\n';
        return 0;
    }
    std::string error;
    const auto verified = plugin.InitializeResources(PreparePluginExecution(plugin, launch), error);
    const auto drained = plugin.DrainResourcesUntil(Clock::now() + std::chrono::seconds(5));
    if (!verified || !drained) {
        throw std::runtime_error("插件资源核验失败：" + error);
    }
    std::cout << json{{"valid", true}, {"plugin_id", plugin.Contract().release.pluginId},
                      {"version", plugin.Contract().release.version}}.dump() << '\n';
    return 0;
}
}  // namespace
}  // namespace dcp::plugin

int main(int argc, char** argv)
{
    return dcp::plugin::RunPluginMain(argc, argv, "插件宿主", dcp::plugin::Run);
}

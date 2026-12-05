#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <gflags/gflags.h>
#include <nlohmann/json.hpp>

#include "AbiPlugin.h"
#include "PluginAbiLibrary.h"
#include "PluginInstanceSetup.h"
#include "PluginPackage.h"
#include "PluginProcessMain.h"
#include "infra/config/YamlReader.h"

DEFINE_string(package, "", "插件包目录，其中必须包含 plugin.json");

namespace dcp::plugin {
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using nlohmann::json;

void ResolveIdentity(json& description, const std::string& kind, PluginCommand& command)
{
    if (kind == "builtin") {
        if (command.mode != PluginCommandMode::kInspect) {
            command.TrackIdentityInput();
            std::string error;
            const auto name = FindBuiltinDisplayName(description.at("plugin_id").get<std::string>(), error);
            if (!name) {
                throw std::invalid_argument(std::move(error));
            }
            description["display_name"] = *name;
        }
        return;
    }
    if (kind != "model") {
        throw std::invalid_argument("插件身份策略未知：" + kind);
    }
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
}

std::chrono::seconds Timeout(std::int64_t seconds)
{
    if (seconds <= 0 || seconds > std::numeric_limits<int>::max() / 1000) {
        throw std::invalid_argument("execution_timeout 必须为 1 至 2147483 的整数秒数");
    }
    return std::chrono::seconds(seconds);
}

void ApplyPolicy(PluginProcessOptions& options, const json& policy, const json& limits, const YamlReader& config)
{
    if (policy.contains("default_timeout_s")) {
        options.executionTimeout = Timeout(policy.at("default_timeout_s").get<std::int64_t>());
    }
    if (policy.value("timeout_overridable", false) && config.Contains("execution_timeout")) {
        options.executionTimeout = Timeout(config.Get<std::int64_t>("execution_timeout"));
    }
    if (config.Contains("max_running")) {
        const auto limit = config.Get<std::int64_t>("max_running");
        if (limit <= 0) {
            throw std::invalid_argument("max_running 必须为正整数");
        }
        options.maxRunning = static_cast<std::size_t>(limit);
    }
    if (config.Contains("enabled_operations")) {
        if (!policy.value("instance_overridable", true)) {
            throw std::invalid_argument("插件发布策略不接受实例覆盖 enabled_operations");
        }
        options.enabledOperations = config.Get<std::vector<std::string>>("enabled_operations");
        if (options.enabledOperations.empty()) {
            throw std::invalid_argument("enabled_operations 显式配置必须为非空操作子集");
        }
    }
    const auto threads = policy.value("threads_per_execution", json(1));
    if (threads == "slots") {
        options.allowedThreads = options.maxRunning.value_or(limits.at("max_running").get<std::size_t>());
    } else {
        if (!threads.is_number_integer() || threads.get<std::uint64_t>() == 0 ||
            threads.get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
            throw std::invalid_argument("插件线程额度必须为 slots 或可表示的正整数");
        }
        options.allowedThreads = threads.get<std::size_t>();
    }
}

int Run(PluginCommand& command)
{
    std::unique_ptr<YamlReader> config;
    if (!command.config.empty()) {
        command.descriptionInputs.push_back(fs::absolute(command.config).lexically_normal().string());
        config = std::make_unique<YamlReader>(command.config);
    }
    const auto packageInputsBegin = command.descriptionInputs.size();
    const auto packageArg = FLAGS_package.empty() && config && config->Contains("package")
                                ? config->Get<std::string>("package")
                                : FLAGS_package;
    if (packageArg.empty()) {
        throw std::invalid_argument("必须指定插件包目录");
    }
    const auto package = PluginPackage::Read(packageArg, DCP_ABI_MACHINE, command.descriptionInputs);
    const auto inspect = command.mode == PluginCommandMode::kInspect;
    if (!config && !inspect) {
        throw std::invalid_argument("必须通过 config 指定实例 YAML");
    }
    const auto business = package.BusinessConfiguration(config.get());
    auto details = package.TrackDescription(business, command.descriptionInputs);
    const auto configuration = business.dump();
    PluginProcessOptions options;
    if (!inspect) {
        options = MakePluginProcessOptions(
            ReadPluginLaunchOptions(*config, package.component, PluginInstanceFields::kOptional)
        );
        options.instanceDescription = std::move(details);
        for (auto index = packageInputsBegin; index < command.descriptionInputs.size(); ++index) {
            options.descriptionInputs.emplace_back(command.descriptionInputs[index]);
        }
    }
    const auto prepare = [&](PluginProcessOptions& effective) -> PluginCreator {
        auto instance = LoadAbiPlugin(package.library, configuration);
        const auto declaration = DescribeAbiPlugin(*instance);
        auto description = declaration;
        const auto policy = description.value("host", json::object());
        description.erase("host");
        const auto identity = policy.value("identity", std::string("builtin"));
        ResolveIdentity(description, identity, command);
        if (inspect) {
            if (config && !policy.value("inspect_with_config", true)) {
                throw std::invalid_argument("inspect 描述编译发布，不接受实例 config");
            }
            AddPluginRuntimeCompatibility(description);
            std::cout << description.dump() << '\n';
            return {};
        }
        const bool native = instance->api.open_input != nullptr;
        effective.hostedExecution = MakeAbiExecutionPorts(native);
        effective.adapter = description.value("adapter", std::string{});
        ConfigurePluginPaths(effective, package.component, policy.value("flat_default_data_directory", false));
        ApplyPolicy(effective, policy, description.at("limits"), *config);
        const auto serve = command.mode == PluginCommandMode::kServe;
        if (serve ||
            (command.mode == PluginCommandMode::kDescribeConfig && policy.value("required_instance_fields", false))) {
            if (policy.value("required_instance_fields", false) && effective.instanceName.empty()) {
                throw std::invalid_argument("实例 YAML 必须指定非空 instance_name");
            }
            ValidatePluginProcessOptions(effective);
        }
        const auto snapshot = serve && policy.value("snapshot", false)
                                  ? effective.payloadDirectory.parent_path() / "input_snapshots"
                                  : fs::path{};
        return [library = package.library, configuration, declaration, description = std::move(description), snapshot,
                native, prepared = std::move(instance)](std::string&) mutable {
            auto entity = std::exchange(prepared, {});
            if (!entity) {
                entity = LoadAbiPlugin(library, configuration);
                if (DescribeAbiPlugin(*entity) != declaration || (entity->api.open_input != nullptr) != native) {
                    throw std::invalid_argument("插件发布声明变化，需要重新接纳实例");
                }
            }
            return CreateAbiPlugin(std::move(entity), description, snapshot);
        };
    };
    if (command.mode == PluginCommandMode::kServe) {
        return RunConfiguredPluginProcess(std::move(options), prepare, &command);
    }
    auto creator = prepare(options);
    if (inspect) {
        return 0;
    }
    std::string error;
    auto plugin = creator(error);
    const auto effective = PreparePluginInstance(*plugin, options, "");
    if (command.mode == PluginCommandMode::kDescribeConfig) {
        std::cout << DescribePluginInstance(*plugin, options, effective).dump() << '\n';
        return 0;
    }
    const auto verified = plugin->InitializeResources(effective.execution.author, error);
    const auto drained = plugin->DrainResourcesUntil(Clock::now() + std::chrono::seconds(5));
    if (!verified || !drained) {
        throw std::runtime_error("插件资源核验失败：" + error);
    }
    std::cout << json{{"valid", true}, {"plugin_id", plugin->Contract().release.pluginId},
                      {"version", plugin->Contract().release.version}}.dump() << '\n';
    return 0;
}
}  // namespace
}  // namespace dcp::plugin

int main(int argc, char** argv)
{
    return dcp::plugin::RunPluginMain(argc, argv, "插件宿主", dcp::plugin::Run);
}

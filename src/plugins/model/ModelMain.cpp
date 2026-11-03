/** @file ModelMain.cpp
 * @brief 外部 Model 包的正式 插件进程入口。
 */
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gflags/gflags.h>
#include <nlohmann/json.hpp>

#include "ModelPackage.h"
#include "ModelPlugin.h"
#include "contracts/PluginContract.h"
#include "infra/config/RuntimeCompatibility.h"
#include "infra/config/YamlReader.h"
#include "infra/log/Log.h"
#include "infra/process/ManagedProcess.h"
#include "plugins/framework/api/PluginExecutionConfig.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/application/PluginIdentityResolver.h"
#include "plugins/framework/application/PluginInstanceSetup.h"
#include "plugins/framework/application/PluginProcessMain.h"

DEFINE_string(config, "", "实例 YAML 文件；路径相对安装根工作目录");
DEFINE_bool(inspect, false, "读取配置指定的包元数据并匹配静态目录，不加载动态库");
DEFINE_bool(describe_config, false, "校验配置与包声明能力并输出实例摘要，不加载动态库");
DEFINE_bool(verify, false, "验证配置指定的身份和动态库 ABI，随后退出");

namespace {
using dcp::plugin::ModelPackage;
using nlohmann::json;

json PackageDescription(const ModelPackage& package, const dcp::plugin::PluginIdentity& identity)
{
    return {
        {"runtime_compatibility", dcp::DescribeRuntimeCompatibility()},
        {"adapter", "model"},
        {"plugin_id", identity.pluginId},
        {"function_type", identity.functionType},
        {"model_id", identity.modelId},
        {"external_name", package.externalName},
        {"display_name", identity.displayName},
        {"version", package.modelVersion},
        {"runtime_version", package.runtimeVersion},
        {"abi", package.abi == dcp::plugin::ModelAbi::kStringRef ? "string_ref" : "cstr"},
        {"success_return_codes", package.successCode},
        {"limits",
         {{"max_running", package.maxRunning},
          {"max_queued", package.maxQueued},
          {"max_input_size", package.maxPayloadSize},
          {"max_result_size", package.maxResultSize}}}
    };
}

std::optional<dcp::plugin::PluginIdentity> ResolvePackage(
    const ModelPackage& package, const std::filesystem::path& databasePath, std::string& error
)
{
    auto resolved = dcp::plugin::ResolveModelIdentity(databasePath, {package.functionType, package.externalName});
    if (resolved.status != dcp::plugin::IdentityResolveStatus::kFound || !resolved.identity) {
        error = "Model 静态身份解析失败：" + resolved.message;
        return std::nullopt;
    }
    if (package.declaredIdentity && *package.declaredIdentity != resolved.identity->pluginId) {
        error = "Model 包可选 id 与自动匹配的目录组合身份不一致";
        return std::nullopt;
    }
    return std::move(*resolved.identity);
}

std::unique_ptr<dcp::plugin::ModelPlugin> CreateModel(
    const std::filesystem::path& modelDirectory, const std::filesystem::path& databasePath, std::string& error
)
{
    auto package = ModelPackage::Read(modelDirectory, error);
    if (!package) {
        return nullptr;
    }
    auto identity = ResolvePackage(*package, databasePath, error);
    if (!identity) {
        return nullptr;
    }
    dcp::PluginRelease selected{std::move(identity->pluginId), package->modelVersion};
    return std::make_unique<dcp::plugin::ModelPlugin>(
        std::move(*package), std::move(selected), std::move(identity->displayName)
    );
}

dcp::plugin::PluginProcessOptions ReadProcessOptions(const dcp::YamlReader& reader)
{
    dcp::plugin::PluginProcessOptions options;
    options.executionTimeout = std::chrono::minutes(30);
    options.endpoint = reader.GetOr<std::string>("endpoint", "");
    options.platformEndpoint = reader.GetOr<std::string>("platform_endpoint", "");
    options.instanceName = reader.GetOr<std::string>("instance_name", "");
    options.logging = dcp::log::LoadLogConfig(reader);
    if (reader.Contains("execution_timeout")) {
        const auto seconds = reader.Get<std::int64_t>("execution_timeout");
        if (seconds <= 0 || seconds > std::numeric_limits<int>::max() / 1000) {
            throw std::invalid_argument("execution_timeout 必须为 1 至 2147483 的整数秒数");
        }
        options.executionTimeout = std::chrono::seconds(seconds);
    }
    dcp::plugin::ConfigurePluginPaths(options, "model");
    if (reader.Contains("max_running")) {
        const auto maxRunning = reader.Get<std::int64_t>("max_running");
        if (maxRunning <= 0) {
            throw std::invalid_argument("max_running 必须为正整数，省略时继承包声明");
        }
        options.maxRunning = static_cast<std::size_t>(maxRunning);
    }
    return options;
}

int Run(dcp::process::ManagedProcess* management, std::vector<std::string>& inputs)
{
    const auto selectedModes =
        static_cast<int>(FLAGS_inspect) + static_cast<int>(FLAGS_describe_config) + static_cast<int>(FLAGS_verify);
    if (FLAGS_config.empty() || selectedModes > 1) {
        std::cerr << "必须通过 config 指定实例 YAML，inspect、describe_config 与 verify 不能混用\n";
        return 1;
    }
    inputs.push_back(std::filesystem::absolute(FLAGS_config).lexically_normal().string());
    const dcp::YamlReader reader(FLAGS_config);
    const auto modelDirectory = reader.Get<std::string>("model_dir");
    if (modelDirectory.empty()) {
        throw std::invalid_argument("model_dir 必须指定实际模型包目录");
    }
    const std::filesystem::path directory(modelDirectory);
    const std::filesystem::path database(dcp::plugin::kPluginDatabasePath);
    inputs.push_back(std::filesystem::absolute(directory / "model_info.json").lexically_normal().string());
    inputs.push_back(std::filesystem::absolute(database).lexically_normal().string());
    std::string error;
    if (FLAGS_inspect) {
        const auto package = ModelPackage::Read(directory, error);
        if (!package) {
            std::cerr << error << '\n';
            return 1;
        }
        const auto identity = ResolvePackage(*package, database, error);
        if (!identity) {
            std::cerr << error << '\n';
            return 1;
        }
        std::cout << PackageDescription(*package, *identity).dump() << '\n';
        return 0;
    }
    auto options = ReadProcessOptions(reader);
    options.descriptionInputs = {directory / "model_info.json", database};
    if (FLAGS_describe_config || FLAGS_verify) {
        auto loaded = CreateModel(directory, database, error);
        if (!loaded) {
            std::cerr << error << '\n';
            return 1;
        }
        // 描述与校验不建立运行代次，也不为配置摘要生成虚构实例身份。
        const std::string noRuntimeInstanceId;
        const auto configuration = dcp::plugin::PreparePluginInstance(*loaded, options, noRuntimeInstanceId);
        const auto& contract = loaded->Contract();
        if (FLAGS_describe_config) {
            auto description = dcp::plugin::DescribePluginInstance(*loaded, options, configuration);
            description["model_dir"] = std::filesystem::absolute(directory).lexically_normal().string();
            std::cout << description.dump() << '\n';
            return 0;
        }
        if (!loaded->InitializeResources(configuration.execution, error)) {
            std::cerr << error << '\n';
            return 1;
        }
        std::cout << json{{"valid", true},
                          {"plugin_id", contract.release.pluginId},
                          {"version", contract.release.version},
                          {"adapter", "model"}}
                         .dump()
                  << '\n';
        return 0;
    }
    options.management = management;
    return dcp::plugin::RunPluginProcess(std::move(options), [directory, database](std::string& failure) {
        return CreateModel(directory, database, failure);
    });
}
}  // namespace

int main(int argc, char** argv)
{
    gflags::SetUsageMessage(
        "外部 Model 插件：从包元数据匹配静态目录身份，再 inspect、describe_config、verify 或启动服务。"
    );
    gflags::ParseCommandLineFlags(&argc, &argv, true);
    std::unique_ptr<dcp::process::ManagedProcess> managed;
    std::vector<std::string> inputs;
    try {
        if (!FLAGS_inspect && !FLAGS_describe_config && !FLAGS_verify) {
            managed = std::make_unique<dcp::process::ManagedProcess>(FLAGS_config);
        }
        const auto code = Run(managed.get(), inputs);
        if (code != 0 && FLAGS_describe_config) {
            std::cerr << "DCP_DESCRIPTION_INPUTS=" << json(inputs).dump() << '\n';
        }
        if (managed) {
            managed->Finish(code);
        }
        return code;
    } catch (const std::exception& error) {
        std::cerr << "Model 进程失败：" << error.what() << '\n';
        if (FLAGS_describe_config) {
            std::cerr << "DCP_DESCRIPTION_INPUTS=" << json(inputs).dump() << '\n';
        }
        if (managed) {
            managed->Finish(1);
        }
        dcp::log::Shutdown();
        return 1;
    }
}

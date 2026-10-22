/** @file ModelMain.cpp
 * @brief 外部 Model 包的正式 v13 插件进程入口。
 */
#include <cstddef>
#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <gflags/gflags.h>
#include <nlohmann/json.hpp>

#include "ModelPackage.h"
#include "ModelPlugin.h"
#include "contracts/PluginContract.h"
#include "infra/log/Log.h"
#include "infra/memory/MemoryBudget.h"
#include "plugins/framework/api/PluginExecutionConfig.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/application/PluginIdentityResolver.h"
#include "plugins/framework/application/PluginInstanceSetup.h"
#include "plugins/framework/application/PluginProcessMain.h"

DEFINE_string(model_dir, "", "外部模型包目录，含 model_info.json 和 lib/");
DEFINE_string(plugin_db, "", "schema 12 插件静态身份目录文件");
DEFINE_bool(inspect, false, "读取包元数据并匹配静态目录，输出实际身份摘要后退出");
DEFINE_bool(describe_config, false, "校验启动配置与包声明能力，输出实例资源摘要后退出，不加载动态库");
DEFINE_bool(verify, false, "验证自动匹配的身份和动态库 ABI，随后退出");
DEFINE_string(listen_endpoint, "", "本实例监听的固定 endpoint");
DEFINE_string(advertise_endpoint, "", "Platform 执行节点可连接的本实例 endpoint");
DEFINE_string(platform_endpoint, "", "接收登记和续租的 Platform 执行节点 endpoint");
DEFINE_string(instance_name, "", "运维实例展示名，缺失时使用 plugin_id");
DEFINE_int64(max_running, -1, "执行槽上限，-1 继承包声明；只能降低");
DEFINE_string(log_file, "plugins/model/logs/model.log", "运行日志文件路径");
DEFINE_string(payload_directory, "plugins/model/data/cache", "本实例临时载荷缓存目录");
DEFINE_uint64(memory_max_bytes, 0, "实例进程的系统内存硬上限，必须显式指定");
DEFINE_uint64(managed_memory_bytes, 0, "实例进程的 DCP 受管内存预算，必须小于硬上限");
DEFINE_uint64(working_memory_bytes, 0, "单次模型调用的工作内存预算，不含输入及结果");

namespace {
using dcp::plugin::ModelPackage;
using nlohmann::json;

json PackageDescription(const ModelPackage& package, const dcp::plugin::PluginIdentity& identity)
{
    return {
        {"adapter", "model"},
        {"plugin_id", identity.pluginId},
        {"function_type", identity.functionType},
        {"model_id", identity.modelId},
        {"external_name", package.externalName},
        {"display_name", identity.displayName},
        {"version", package.modelVersion},
        {"runtime_version", package.runtimeVersion},
        {"abi", package.abi == dcp::plugin::ModelAbi::kStringRef ? "string_ref" : "cstr"},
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

dcp::plugin::PluginProcessOptions ReadProcessOptions()
{
    dcp::plugin::PluginProcessOptions options;
    options.memoryMaxBytes = FLAGS_memory_max_bytes;
    options.managedMemoryBytes = FLAGS_managed_memory_bytes;
    options.workingMemoryBytes = FLAGS_working_memory_bytes;
    if (options.managedMemoryBytes == 0 || options.memoryMaxBytes <= options.managedMemoryBytes ||
        options.workingMemoryBytes == 0 || options.workingMemoryBytes >= options.managedMemoryBytes) {
        throw std::invalid_argument("Model 必须显式配置有效 memory_max_bytes/managed_memory_bytes/working_memory_bytes"
        );
    }
    options.payloadDirectory = FLAGS_payload_directory;
    options.listenEndpoint = FLAGS_listen_endpoint;
    options.advertiseEndpoint = FLAGS_advertise_endpoint;
    options.platformEndpoint = FLAGS_platform_endpoint;
    options.instanceName = FLAGS_instance_name;
    options.logFile = FLAGS_log_file;
    if (FLAGS_max_running < -1) {
        throw std::invalid_argument("max_running 仅支持 -1 继承包声明或正整数并发上限");
    }
    if (FLAGS_max_running >= 0) {
        options.maxRunning = static_cast<std::size_t>(FLAGS_max_running);
    }
    return options;
}

int Run()
{
    const auto selectedModes =
        static_cast<int>(FLAGS_inspect) + static_cast<int>(FLAGS_describe_config) + static_cast<int>(FLAGS_verify);
    if (FLAGS_model_dir.empty() || FLAGS_plugin_db.empty() || selectedModes > 1) {
        std::cerr << "必须指定 model_dir 和 schema 12 的 plugin_db，inspect、describe_config 与 verify 不能混用\n";
        return 1;
    }
    const std::filesystem::path directory(FLAGS_model_dir);
    const std::filesystem::path database(FLAGS_plugin_db);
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
    auto options = ReadProcessOptions();
    if (!FLAGS_describe_config) {
        dcp::memory::VerifyProcessMemoryBoundary(options.memoryMaxBytes);
    }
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
            std::cout << json{{"adapter", "model"},
                              {"plugin_id", contract.release.pluginId},
                              {"version", contract.release.version},
                              {"instance_name", configuration.instanceName},
                              {"endpoint", options.advertiseEndpoint},
                              {"platform_endpoint", options.platformEndpoint},
                              {"log_file", options.logFile},
                              {"memory_max_bytes", options.memoryMaxBytes},
                              {"managed_memory_bytes", options.managedMemoryBytes},
                              {"working_memory_bytes", options.workingMemoryBytes},
                              {"limits", {{"max_running", configuration.execution.maxActiveExecutions},
                                          {"max_queued", configuration.execution.maxQueuedTasks},
                                          {"max_queued_size", configuration.execution.maxQueuedInputBytes},
                                          {"max_input_size", configuration.execution.operations.front().maxInputBytes},
                                          {"max_result_size", configuration.execution.operations.front().maxResultBytes}}}}
                             .dump()
                      << '\n';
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
    return dcp::plugin::RunPluginProcess(std::move(options), [directory, database](std::string& failure) {
        return CreateModel(directory, database, failure);
    });
}

}  // namespace

int main(int argc, char** argv)
{
    gflags::SetUsageMessage(
        "外部 Model v13 插件：从包元数据匹配静态目录身份，再 inspect、describe_config、verify 或启动服务。"
    );
    gflags::ParseCommandLineFlags(&argc, &argv, true);
    try {
        return Run();
    } catch (const std::exception& error) {
        std::cerr << "Model 进程失败：" << error.what() << '\n';
        dcp::log::Shutdown();
        return 1;
    }
}

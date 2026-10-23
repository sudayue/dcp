#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <gflags/gflags.h>
#include <nlohmann/json.hpp>

#include "FastAcousticPlugin.h"
#include "contracts/PluginContract.h"
#include "infra/config/YamlReader.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/application/PluginIdentityResolver.h"
#include "plugins/framework/application/PluginInstanceSetup.h"
#include "plugins/framework/application/PluginProcessMain.h"

DEFINE_string(config, "", "实例 YAML 文件；公共启动参数从此文件读取，路径相对启动工作目录");
DEFINE_bool(describe_config, false, "校验实例配置并输出运维字段，随后退出");
DEFINE_bool(inspect, false, "输出插件登记描述");
DEFINE_bool(verify, false, "核验插件静态身份后退出，版本来自编译合同");

namespace {
namespace acoustic = dcp::fast_acoustic_plugin;

acoustic::Configuration ReadConfiguration(
    const dcp::plugin::PluginProcessOptions& options, const dcp::YamlReader& reader
)
{
    acoustic::Configuration result;
    result.snapshotDirectory = "plugins/acoustic/data/acoustic/input_snapshots";
    if (!options.enabledOperations.empty()) {
        throw std::invalid_argument("FastAcoustic 的操作和输入/结果额度固定在代码，不接受实例覆盖");
    }
    result.snapshotDirectory = reader.GetOr<std::string>("snapshot_directory", result.snapshotDirectory.string());
    if (result.snapshotDirectory.empty()) {
        throw std::invalid_argument("snapshot_directory 必须为非空的实例独占目录");
    }
    return result;
}

bool VerifyIdentity(
    const std::filesystem::path& databasePath, std::string_view pluginId, std::string& displayName, std::string& error
)
{
    const auto resolved = dcp::plugin::ResolvePluginIdentity(databasePath, pluginId);
    if (resolved.status != dcp::plugin::IdentityResolveStatus::kFound || !resolved.identity) {
        error = "内置声学静态身份校验失败：" + resolved.message;
        return false;
    }
    if (!resolved.identity->adapter.empty()) {
        error = "内置声学的加载适配器不匹配";
        return false;
    }
    displayName = resolved.identity->displayName;
    return true;
}

std::unique_ptr<dcp::plugin::Plugin> CreateAcoustic(
    const std::filesystem::path& databasePath, const acoustic::Configuration& configuration, std::string& error
)
{
    // 临时对象只提供发布属性，构造阶段不创建后台资源。
    const acoustic::FastAcousticPlugin publication(configuration);
    std::string displayName;
    if (!VerifyIdentity(databasePath, publication.Contract().release.pluginId, displayName, error)) {
        return nullptr;
    }
    return std::make_unique<acoustic::FastAcousticPlugin>(configuration, std::move(displayName));
}
int Run()
{
    const auto inspectionModes =
        static_cast<int>(FLAGS_describe_config) + static_cast<int>(FLAGS_inspect) + static_cast<int>(FLAGS_verify);
    if (inspectionModes > 1) {
        throw std::invalid_argument("describe_config、inspect 与 verify 不能同时启用");
    }
    if (FLAGS_config.empty() && !FLAGS_inspect) {
        throw std::invalid_argument("必须通过 config 指定实例 YAML");
    }
    if (FLAGS_inspect && !FLAGS_config.empty()) {
        throw std::invalid_argument("inspect 描述编译发布，不接受实例 config");
    }
    const acoustic::FastAcousticPlugin publication({});
    const auto& contract = publication.Contract();
    if (FLAGS_inspect) {
        const auto& limits = publication.PublishedLimits();
        nlohmann::json operations = nlohmann::json::array();
        for (const auto& operation : contract.operations) {
            operations.push_back(
                {{"name", operation.name},
                 {"input_encoding", operation.inputEncoding == dcp::PayloadEncoding::kJson ? "json" : "protobuf"},
                 {"output_encoding", "binary"}}
            );
        }
        std::cout << nlohmann::json{{"plugin_id", contract.release.pluginId},
                                    {"display_name", publication.DisplayName()},
                                    {"adapter", ""},
                                    {"version", contract.release.version},
                                    {"operations", std::move(operations)},
                                    {"limits",
                                     {{"max_running", limits.maxActiveExecutions},
                                      {"max_queued", limits.maxQueuedTasks},
                                      {"max_queued_size", limits.maxQueuedInputBytes},
                                      {"max_input_size", limits.maxInputBytes},
                                      {"max_result_size", limits.maxResultBytes}}}}
                         .dump()
                  << '\n';
        return 0;
    }
    const dcp::YamlReader reader(FLAGS_config);
    const auto maxRunning = reader.GetOr<std::size_t>("max_running", publication.PublishedLimits().maxActiveExecutions);
    if (maxRunning == 0 || maxRunning > publication.PublishedLimits().maxActiveExecutions) {
        throw std::invalid_argument("max_running 必须在 1 至 8 范围内");
    }
    const auto pluginDb = reader.Get<std::string>("plugin_db");
    if (pluginDb.empty()) {
        throw std::invalid_argument("必须指定 Schema 12 的 plugin_db");
    }
    const std::filesystem::path databasePath(pluginDb);
    std::string error;
    if (FLAGS_verify) {
        dcp::plugin::PluginProcessOptions resources;
        resources.memoryMaxBytes = reader.Get<std::size_t>("memory_max_bytes");
        resources.managedMemoryBytes = reader.Get<std::size_t>("managed_memory_bytes");
        if (resources.managedMemoryBytes == 0 || resources.memoryMaxBytes <= resources.managedMemoryBytes) {
            throw std::invalid_argument("声学校验必须显式提供 0 < managed_memory_bytes < memory_max_bytes");
        }
        resources.workingMemoryBytes = 256 * 1024 * 1024;
        resources.workingMemoryIncludesInputAndResult = true;
        resources.maxRunning = maxRunning;
        dcp::memory::VerifyProcessMemoryBoundary(resources.memoryMaxBytes);
        auto candidate = CreateAcoustic(databasePath, acoustic::Configuration{}, error);
        if (!candidate) {
            std::cerr << error << '\n';
            return 1;
        }
        (void)dcp::plugin::PreparePluginInstance(*candidate, resources, dcp::GenerateUuidV4());
        std::cout
            << nlohmann::
                   json{{"valid", true}, {"plugin_id", contract.release.pluginId}, {"version", contract.release.version}}
                       .dump()
            << '\n';
        return 0;
    }
    auto options = dcp::plugin::ReadPluginProcessOptions(
        reader, "plugins/acoustic/data/cache", "plugins/acoustic/logs/acoustic.log"
    );
    auto configuration = ReadConfiguration(options, reader);
    options.workingMemoryBytes = 256 * 1024 * 1024;
    options.workingMemoryIncludesInputAndResult = true;
    options.maxRunning = maxRunning;
    options.allowedThreads = *options.maxRunning;
    if (FLAGS_describe_config) {
        dcp::plugin::ValidatePluginProcessOptions(options);
        const auto setup = dcp::plugin::PreparePluginInstance(publication, options, dcp::GenerateUuidV4());
        std::cout << nlohmann::json{{"instance_name", options.instanceName},
                                    {"memory_max_bytes", options.memoryMaxBytes},
                                    {"managed_memory_bytes", options.managedMemoryBytes},
                                    {"max_running", setup.execution.maxActiveExecutions},
                                    {"plugin_id", contract.release.pluginId},
                                    {"endpoint", options.advertiseEndpoint},
                                    {"listen_endpoint", options.listenEndpoint},
                                    {"platform_endpoint", options.platformEndpoint},
                                    {"enabled_operations", {contract.operations.front().name}},
                                    {"shutdown_timeout", options.shutdownTimeout.count()},
                                    {"log_file", options.logFile}}
                         .dump()
                  << '\n';
        return 0;
    }
    auto creator = [databasePath, configuration = std::move(configuration)](std::string& failure) {
        return CreateAcoustic(databasePath, configuration, failure);
    };
    dcp::memory::VerifyProcessMemoryBoundary(options.memoryMaxBytes);
    return dcp::plugin::RunPluginProcess(std::move(options), std::move(creator));
}
}  // namespace
int main(int argc, char** argv)
{
    gflags::ParseCommandLineFlags(&argc, &argv, true);
    try {
        return Run();
    } catch (const std::exception& error) {
        std::cerr << "内置声学 进程失败：" << error.what() << '\n';
        dcp::log::Shutdown();
        return 1;
    }
}

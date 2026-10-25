#include <iostream>
#include <limits>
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

acoustic::Configuration ReadConfiguration(const dcp::plugin::PluginProcessOptions& options, std::size_t maxRunning)
{
    acoustic::Configuration result;
    result.maxRunning = maxRunning;
    result.snapshotDirectory = options.payloadDirectory.parent_path() / "input_snapshots";
    if (!options.enabledOperations.empty()) {
        throw std::invalid_argument("FastAcoustic 的操作和输入/结果额度固定在代码，不接受实例覆盖");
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
    if (FLAGS_inspect) {
        const acoustic::FastAcousticPlugin publication({});
        const auto& contract = publication.Contract();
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
    const auto maxRunning = reader.GetOr<std::size_t>("max_running", acoustic::Configuration{}.maxRunning);
    if (maxRunning == 0 || maxRunning > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("max_running 必须为原核 int 线程计数可表示的正整数");
    }
    const std::filesystem::path databasePath(dcp::plugin::kPluginDatabasePath);
    std::string error;
    if (FLAGS_verify) {
        dcp::plugin::PluginProcessOptions resources;
        resources.memoryMaxBytes = reader.GetBytes("memory_max_mib", "memory_max_bytes", resources.memoryMaxBytes);
        resources.managedMemoryBytes =
            reader.GetBytes("managed_memory_mib", "managed_memory_bytes", resources.managedMemoryBytes);
        if (resources.managedMemoryBytes == 0 || resources.memoryMaxBytes <= resources.managedMemoryBytes) {
            throw std::invalid_argument("声学校验须满足 0 < managed_memory_mib < memory_max_mib（兼容旧 *_bytes）");
        }
        resources.workingMemoryBytes = 256 * 1024 * 1024;
        resources.workingMemoryIncludesInputAndResult = true;
        resources.maxRunning = maxRunning;
        dcp::memory::VerifyProcessMemoryBoundary(resources.memoryMaxBytes);
        acoustic::Configuration configuration;
        configuration.maxRunning = maxRunning;
        auto candidate = CreateAcoustic(databasePath, configuration, error);
        if (!candidate) {
            std::cerr << error << '\n';
            return 1;
        }
        (void)dcp::plugin::PreparePluginInstance(*candidate, resources, dcp::GenerateUuidV4());
        const auto& contract = candidate->Contract();
        std::cout
            << nlohmann::
                   json{{"valid", true}, {"plugin_id", contract.release.pluginId}, {"version", contract.release.version}}
                       .dump()
            << '\n';
        return 0;
    }
    auto options = dcp::plugin::ReadPluginProcessOptions(reader);
    dcp::plugin::ConfigurePluginPaths(options, "acoustic");
    auto configuration = ReadConfiguration(options, maxRunning);
    const acoustic::FastAcousticPlugin publication(configuration);
    const auto& contract = publication.Contract();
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
                                    {"max_result_size", publication.PublishedLimits().maxResultBytes},
                                    {"plugin_id", contract.release.pluginId},
                                    {"endpoint", options.endpoint},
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

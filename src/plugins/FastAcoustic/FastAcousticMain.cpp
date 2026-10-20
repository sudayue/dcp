#include <algorithm>
#include <chrono>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <gflags/gflags.h>
#include <nlohmann/json.hpp>

#include "FastAcousticPlugin.h"
#include "contracts/PluginContract.h"
#include "infra/config/YamlReader.h"
#include "infra/crypto/Sha256.h"
#include "infra/log/LogConfig.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/application/PluginIdentityResolver.h"
#include "plugins/framework/application/PluginProcessMain.h"

DEFINE_string(config, "", "实例 YAML 文件；公共启动参数从此文件读取，路径相对启动工作目录");
DEFINE_bool(describe_config, false, "校验实例配置并输出运维字段，随后退出");
DEFINE_string(plugin_db, "", "schema 10 静态身份库文件");
DEFINE_bool(inspect, false, "输出插件登记描述");
DEFINE_bool(verify, false, "核验固定发布与静态登记后退出");
DEFINE_string(listen_endpoint, "", "本进程固定监听 endpoint");
DEFINE_string(advertise_endpoint, "", "Platform 执行节点可以访问的实例 endpoint");
DEFINE_string(platform_endpoint, "", "接收注册和续租的 Platform 执行节点 endpoint");
DEFINE_string(instance_name, "", "运维实例展示名");
DEFINE_uint64(solver_threads, 1, "单次求解线程预算，支持 1 至 8");
DEFINE_string(log_file, "plugins/acoustic/logs/acoustic.log", "实例日志文件");

namespace {
namespace acoustic = dcp::fast_acoustic_plugin;

acoustic::Configuration ReadConfiguration(
    const dcp::plugin::PluginProcessOptions& options, const dcp::YamlReader* reader
)
{
    acoustic::Configuration result;
    result.solverThreads = options.allowedThreads;
    dcp::crypto::Sha256 snapshotIdentity;
    snapshotIdentity.Update(options.instanceName.data(), options.instanceName.size());
    snapshotIdentity.Update(options.listenEndpoint.data(), options.listenEndpoint.size());
    result.snapshotDirectory =
        std::filesystem::path("plugins/acoustic/data/input_snapshots") / snapshotIdentity.Finish();
    if (options.maxRunning || options.maxQueued || options.maxQueuedSize || options.maxInputSize ||
        options.maxResultSize || !options.enabledOperations.empty()) {
        throw std::invalid_argument("FastAcoustic 的操作、并发和输入/结果额度固定在代码，不接受实例覆盖");
    }
    if (reader != nullptr) {
        reader->Fill("solver_threads", result.solverThreads);
        result.snapshotDirectory = reader->GetOr<std::string>("snapshot_directory", result.snapshotDirectory.string());
    }
    if (result.solverThreads < 1 || result.solverThreads > 8) {
        throw std::invalid_argument("solver_threads 必须在 1 至 8 范围内");
    }
    if (result.snapshotDirectory.empty()) {
        throw std::invalid_argument("snapshot_directory 必须为非空的实例独占目录");
    }
    return result;
}

bool VerifyIdentity(
    const std::filesystem::path& databasePath, const dcp::PluginContract& contract, std::string& displayName,
    std::string& error
)
{
    const auto identity =
        dcp::plugin::ResolvePluginRelease(databasePath, contract.release.pluginId, contract.release.version);
    if (identity.status != dcp::plugin::IdentityResolveStatus::kFound || !identity.release) {
        error = "内置声学发布身份校验失败：" + identity.message;
        return false;
    }
    if (!identity.release->adapter.empty()) {
        error = "内置声学的加载适配器不匹配";
        return false;
    }
    displayName = identity.release->displayName;
    return true;
}

std::unique_ptr<dcp::plugin::Plugin> CreateAcoustic(
    const std::filesystem::path& databasePath, const acoustic::Configuration& configuration, std::string& error
)
{
    // 临时对象只提供发布属性，构造阶段不创建后台资源。
    const acoustic::FastAcousticPlugin publication(configuration);
    std::string displayName;
    if (!VerifyIdentity(databasePath, publication.Contract(), displayName, error)) {
        return nullptr;
    }
    return std::make_unique<acoustic::FastAcousticPlugin>(configuration, std::move(displayName));
}
int Run()
{
    auto pluginDb = FLAGS_plugin_db;
    auto logFile = FLAGS_log_file;
    const acoustic::FastAcousticPlugin publication({});
    const auto& contract = publication.Contract();
    dcp::plugin::PluginProcessOptions options;
    options.payloadDirectory = "plugins/acoustic/data/cache";
    // 无实例配置的 inspect/verify 只处理发布身份，正常缺失部署策略。
    std::optional<acoustic::Configuration> configuration;
    if (!FLAGS_config.empty()) {
        for (const auto* name :
             {"listen_endpoint", "advertise_endpoint", "platform_endpoint", "instance_name", "solver_threads"}) {
            if (!gflags::GetCommandLineFlagInfoOrDie(name).is_default) {
                throw std::invalid_argument("config 与单独的公共启动参数不能混用；请在实例 YAML 中修改");
            }
        }
        const dcp::YamlReader reader(FLAGS_config);
        if (gflags::GetCommandLineFlagInfoOrDie("plugin_db").is_default) {
            reader.Fill("plugin_db", pluginDb);
        }
        if (gflags::GetCommandLineFlagInfoOrDie("log_file").is_default) {
            reader.Fill("log_file", logFile);
        }
        options = dcp::plugin::ReadPluginProcessOptions(reader, options.payloadDirectory);
        configuration = ReadConfiguration(options, &reader);
        options.allowedThreads = configuration->solverThreads;
        if (FLAGS_describe_config || FLAGS_inspect || FLAGS_verify) {
            dcp::plugin::ValidatePluginProcessOptions(options);
        }
    }
    if (FLAGS_describe_config) {
        if (FLAGS_config.empty()) {
            throw std::invalid_argument("describe_config 必须指定实例 config");
        }
        std::cout << nlohmann::json{{"instance_name", options.instanceName},
                                    {"plugin_id", contract.release.pluginId},
                                    {"endpoint", options.advertiseEndpoint},
                                    {"listen_endpoint", options.listenEndpoint},
                                    {"platform_endpoint", options.platformEndpoint},
                                    {"enabled_operations", {contract.operations.front().name}},
                                    {"shutdown_timeout", options.shutdownTimeout.count()},
                                    {"log_file", logFile}}
                         .dump()
                  << '\n';
        return 0;
    }
    if (FLAGS_inspect && FLAGS_verify) {
        throw std::invalid_argument("inspect 与 verify 不能同时启用");
    }
    if (FLAGS_inspect) {
        const auto& limits = publication.PublishedLimits();
        nlohmann::json operations = nlohmann::json::array();
        for (const auto& operation : contract.operations) {
            operations.push_back(
                {{"name", operation.name},
                 {"kind", operation.kind == dcp::PluginOperationKind::kWorkflow ? "Workflow" : "Compute"},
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
    if (pluginDb.empty()) {
        throw std::invalid_argument("必须指定 Schema 10 的 plugin_db");
    }
    const std::filesystem::path databasePath(pluginDb);
    std::string error;
    if (FLAGS_verify) {
        std::string displayName;
        if (!VerifyIdentity(databasePath, contract, displayName, error)) {
            std::cerr << error << '\n';
            return 1;
        }
        const auto& release = contract;
        std::cout << nlohmann::json{{"valid", true},
                                    {"plugin_id", release.release.pluginId},
                                    {"version", release.release.version},
}
                         .dump()
                  << '\n';
        return 0;
    }
    if (!configuration) {
        if (FLAGS_solver_threads < 1 || FLAGS_solver_threads > 8) {
            throw std::invalid_argument("solver_threads 必须在 1 至 8 范围内");
        }
        options.listenEndpoint = FLAGS_listen_endpoint;
        options.advertiseEndpoint = FLAGS_advertise_endpoint;
        options.platformEndpoint = FLAGS_platform_endpoint;
        options.instanceName = FLAGS_instance_name;
        options.allowedThreads = static_cast<std::size_t>(FLAGS_solver_threads);
        configuration = ReadConfiguration(options, nullptr);
    }
    options.allowedThreads = configuration->solverThreads;
    auto creator = [databasePath, configuration = std::move(*configuration)](std::string& failure) {
        return CreateAcoustic(databasePath, configuration, failure);
    };
    return dcp::plugin::RunPluginProcess(std::move(options), std::move(creator), logFile);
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

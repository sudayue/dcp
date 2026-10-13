#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <gflags/gflags.h>
#include <nlohmann/json.hpp>

#include "acoustic_plugin/AcousticPlugin.h"
#include "acoustic_protocol/AcousticProtocol.h"
#include "contracts/PluginContract.h"
#include "infra/config/YamlReader.h"
#include "infra/crypto/Sha256.h"
#include "infra/log/LogConfig.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/application/PluginIdentityResolver.h"
#include "plugins/framework/application/PluginProcessMain.h"

DEFINE_string(config, "", "实例 YAML 文件；公共启动参数从此文件读取，路径相对启动工作目录");
DEFINE_bool(describe_config, false, "校验实例配置并输出运维字段，随后退出");
DEFINE_string(plugin_db, "", "schema 8 静态身份库文件");
DEFINE_bool(inspect, false, "输出运行中可执行文件的实际摘要和登记描述");
DEFINE_bool(verify, false, "核验固定发布与静态登记后退出");
DEFINE_string(listen_endpoint, "", "本进程固定监听 endpoint");
DEFINE_string(advertise_endpoint, "", "Worker 可以访问的实例 endpoint");
DEFINE_string(platform_endpoint, "", "接收注册和续租的 Worker endpoint");
DEFINE_string(instance_name, "", "运维实例展示名");
DEFINE_uint64(solver_threads, 1, "单次求解线程预算，支持 1 至 8");
DEFINE_int64(execution_timeout, 120000, "算法故障看门狗期限，单位 ms，0 禁用");
DEFINE_int64(shutdown_timeout, 5000, "实际执行排空期限，单位 ms");
DEFINE_string(log_file, "./logs/acoustic.log", "实例日志文件");

namespace {
std::string ExecutableDigest()
{
    dcp::crypto::Sha256 digest;
    // /proc/self/exe 绑定已启动映像，磁盘文件被替换后仍描述本进程的实际实现。
    std::ifstream stream("/proc/self/exe", std::ios::binary);
    if (!stream) {
        throw std::runtime_error("无法读取内置插件实际映像");
    }
    std::array<char, 65536> buffer{};
    while (stream) {
        stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        digest.Update(buffer.data(), static_cast<std::size_t>(stream.gcount()));
    }
    if (!stream.eof()) {
        throw std::runtime_error("读取内置插件实际映像失败");
    }
    return digest.Finish();
}
bool VerifyIdentity(dcp::PluginDefinition& descriptor, std::string& error)
{
    const dcp::plugin::PluginIdentityResolver resolver(FLAGS_plugin_db);
    const auto identity =
        resolver.Resolve(descriptor.release.pluginId, descriptor.release.version, descriptor.release.packageDigest);
    if (identity.status != dcp::plugin::IdentityResolveStatus::kFound || !identity.release) {
        error = "内置声学发布身份校验失败：" + identity.message;
        return false;
    }
    if (!identity.release->adapter.empty()) {
        error = "内置声学的加载适配器不匹配";
        return false;
    }
    descriptor.displayName = identity.release->displayName;
    return true;
}
std::optional<dcp::plugin::LoadedPlugin> Load(
    dcp::PluginDefinition descriptor, const dcp::plugin::PluginProcessOptions& options, std::string& error
)
{
    if (!VerifyIdentity(descriptor, error)) {
        return std::nullopt;
    }
    return dcp::plugin::CreateAcousticPlugin(std::move(descriptor), options, FLAGS_config);
}
int Run()
{
    if (!FLAGS_config.empty()) {
        dcp::plugin::ApplyPluginProcessConfig(
            FLAGS_config,
            {"listen_endpoint", "advertise_endpoint", "platform_endpoint", "instance_name", "execution_timeout",
             "shutdown_timeout", "solver_threads"},
            FLAGS_plugin_db, FLAGS_log_file
        );
    }
    if (FLAGS_describe_config) {
        if (FLAGS_config.empty()) {
            throw std::invalid_argument("describe_config 必须指定实例 config");
        }
        const dcp::YamlReader reader(FLAGS_config);
        const auto options = dcp::plugin::ReadPluginProcessOptions(reader);
        dcp::plugin::ValidateAcousticConfiguration(options, FLAGS_config);
        std::cout << nlohmann::json{{"instance_name", options.instanceName},
                                    {"endpoint", options.advertiseEndpoint},
                                    {"platform_endpoint", options.platformEndpoint},
                                    {"enabled_operations", options.enabledOperations},
                                    {"shutdown_timeout", options.shutdownTimeout.count()},
                                    {"log_file", FLAGS_log_file}}
                         .dump()
                  << '\n';
        return 0;
    }
    if (FLAGS_inspect && FLAGS_verify) {
        throw std::invalid_argument("inspect 与 verify 不能同时启用");
    }
    auto descriptor = dcp::plugin::AcousticDescriptor(ExecutableDigest());
    if (FLAGS_inspect) {
        const auto& limits = descriptor.limits;
        nlohmann::json operations = nlohmann::json::array();
        for (const auto& operation : descriptor.operations) {
            operations.push_back(
                {{"name", operation.name},
                 {"kind", operation.kind == dcp::PluginOperationKind::kWorkflow ? "Workflow" : "Compute"},
                 {"visibility", operation.visibility == dcp::PluginOperationVisibility::kPublic ? "Public" : "Internal"
                 },
                 {"input_encoding", operation.inputEncoding == dcp::PayloadEncoding::kJson ? "json" : "protobuf"},
                 {"output_encoding", operation.outputEncoding == dcp::PayloadEncoding::kJson ? "json" : "protobuf"}}
            );
        }
        std::cout << nlohmann::json{{"plugin_id", descriptor.release.pluginId},
                                    {"display_name", descriptor.displayName},
                                    {"adapter", ""},
                                    {"version", descriptor.release.version},
                                    {"package_digest", descriptor.release.packageDigest},
                                    {"operations", std::move(operations)},
                                    {"limits",
                                     {{"max_running", limits.maxRunning},
                                      {"max_queued", limits.maxQueued},
                                      {"max_queued_size", limits.maxQueuedSize},
                                      {"max_input_size", limits.maxInputSize},
                                      {"max_result_size", limits.maxResultSize}}}}
                         .dump()
                  << '\n';
        return 0;
    }
    if (FLAGS_plugin_db.empty()) {
        throw std::invalid_argument("必须指定 Schema 8 的 plugin_db");
    }
    std::string error;
    if (FLAGS_verify) {
        if (!VerifyIdentity(descriptor, error)) {
            std::cerr << error << '\n';
            return 1;
        }
        const auto& release = descriptor;
        std::cout << nlohmann::json{{"valid", true},
                                    {"plugin_id", release.release.pluginId},
                                    {"version", release.release.version},
                                    {"package_digest", release.release.packageDigest}}
                         .dump()
                  << '\n';
        return 0;
    }
    if (FLAGS_solver_threads < 1 || FLAGS_solver_threads > 8) {
        throw std::invalid_argument("solver_threads 必须在 1 至 8 范围内");
    }
    dcp::plugin::PluginProcessOptions options;
    if (!FLAGS_config.empty()) {
        options = dcp::plugin::ReadPluginProcessOptions(dcp::YamlReader(FLAGS_config));
    } else {
        options.listenEndpoint = FLAGS_listen_endpoint;
        options.advertiseEndpoint = FLAGS_advertise_endpoint;
        options.platformEndpoint = FLAGS_platform_endpoint;
        options.instanceName = FLAGS_instance_name;
        options.allowedThreads = static_cast<std::size_t>(FLAGS_solver_threads);
        options.executionTimeout = std::chrono::milliseconds(FLAGS_execution_timeout);
        options.shutdownTimeout = std::chrono::milliseconds(FLAGS_shutdown_timeout);
    }
    if (options.allowedThreads > 8) {
        throw std::invalid_argument("solver_threads 必须在 1 至 8 范围内");
    }
    options.operationCapabilities = {
        {std::string(dcp::acoustic_plugin::kCalculateOperation), dcp::acoustic::kMaxCalculationRequestBytes,
         dcp::acoustic::kMaxCalculationResultBytes},
        {std::string(dcp::acoustic_plugin::kSolveSectionOperation), dcp::acoustic::kMaxSectionMessageBytes,
         dcp::acoustic::kMaxSectionResultBytes}
    };
    dcp::plugin::ValidatePluginProcessOptions(options);
    auto loader = [descriptor = std::move(descriptor), loadingOptions = options](std::string& failure) {
        return Load(descriptor, loadingOptions, failure);
    };
    return dcp::plugin::RunPluginProcess(std::move(options), std::move(loader), FLAGS_log_file);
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

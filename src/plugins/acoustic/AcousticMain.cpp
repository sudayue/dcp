#include <algorithm>
#include <array>
#include <csignal>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <brpc/server.h>
#include <gflags/gflags.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include "AcousticConfiguration.h"
#include "AcousticExecutor.h"
#include "AcousticWorkflow.h"
#include "acoustic/codec/CalculationJson.h"
#include "infra/config/YamlReader.h"
#include "infra/log/LogConfig.h"
#include "plugins/framework/PluginDefinition.h"
#include "plugins/framework/application/HostProcessExitGuard.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/application/PluginIdentityResolver.h"

DEFINE_string(config, "", "实例 YAML 文件；公共启动参数从此文件读取，路径相对启动工作目录");
DEFINE_bool(describe_config, false, "校验实例配置并输出运维字段，随后退出");
DEFINE_string(plugin_db, "", "schema 6 静态身份库文件");
DEFINE_bool(inspect, false, "输出运行中可执行文件的实际摘要和登记描述");
DEFINE_bool(verify, false, "核验固定发布与静态登记后退出");
DEFINE_string(listen_endpoint, "", "本进程固定监听 endpoint");
DEFINE_string(advertise_endpoint, "", "Worker 可以访问的实例 endpoint");
DEFINE_string(platform_endpoint, "", "接收注册和续租的 Worker endpoint");
DEFINE_string(instance_name, "", "运维实例展示名");
DEFINE_uint64(solver_threads, 1, "单次求解线程预算，支持 1 至 8");
DEFINE_int64(execution_timeout_ms, 120000, "算法故障看门狗期限，0 禁用");
DEFINE_int64(shutdown_timeout_ms, 5000, "实际执行排空期限");
DEFINE_string(log_file, "./logs/acoustic.log", "实例日志文件");

namespace {
std::string ExecutableDigest()
{
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> digest(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!digest || EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("无法初始化内置插件摘要");
    }
    // /proc/self/exe 绑定已启动映像，磁盘文件被替换后仍描述本进程的实际实现。
    std::ifstream stream("/proc/self/exe", std::ios::binary);
    if (!stream) {
        throw std::runtime_error("无法读取内置插件实际映像");
    }
    std::array<char, 65536> buffer{};
    while (stream) {
        stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        if (EVP_DigestUpdate(digest.get(), buffer.data(), static_cast<std::size_t>(stream.gcount())) != 1) {
            throw std::runtime_error("计算内置插件摘要失败");
        }
    }
    if (!stream.eof()) {
        throw std::runtime_error("读取内置插件实际映像失败");
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> bytes{};
    unsigned int length = 0;
    if (EVP_DigestFinal_ex(digest.get(), bytes.data(), &length) != 1 || length != 32) {
        throw std::runtime_error("获取内置插件摘要失败");
    }
    constexpr std::string_view kHex = "0123456789abcdef";
    std::string output;
    output.reserve(64);
    for (unsigned int index = 0; index < length; ++index) {
        output.push_back(kHex[bytes[index] >> 4]);
        output.push_back(kHex[bytes[index] & 15]);
    }
    return output;
}
bool VerifyIdentity(dcp::plugin::PluginDefinition& descriptor, std::string& error)
{
    const dcp::plugin::PluginIdentityResolver resolver(FLAGS_plugin_db);
    const auto identity =
        resolver.Resolve(descriptor.release.pluginId, descriptor.release.version, descriptor.release.packageDigest);
    if (identity.status != dcp::plugin::IdentityResolveStatus::kFound || !identity.release) {
        error = "内置声学发布身份校验失败：" + identity.message;
        return false;
    }
    if (identity.release->source != dcp::PluginSource::kBuiltin || !identity.release->adapter.empty()) {
        error = "内置声学的静态来源或适配器不匹配";
        return false;
    }
    descriptor.metadata.displayName = identity.release->displayName;
    return true;
}
std::optional<dcp::plugin::LoadedPlugin> Load(
    dcp::plugin::PluginDefinition descriptor, const dcp::plugin::PluginProcessOptions& options, std::string& error
)
{
    if (!VerifyIdentity(descriptor, error)) {
        return std::nullopt;
    }
    std::unique_ptr<dcp::plugin::PluginWorkflowExecutor> workflow;
    if (options.enabledOperations.empty() ||
        std::find(options.enabledOperations.begin(), options.enabledOperations.end(), "calculate") !=
            options.enabledOperations.end()) {
        if (FLAGS_config.empty()) {
            throw std::invalid_argument("启用calculate必须提供含datasets的实例config");
        }
        auto catalog = dcp::plugin::ReadAcousticDataCatalog(dcp::YamlReader(FLAGS_config), FLAGS_config);
        dcp::plugin::AcousticWorkflowOptions workflowOptions;
        workflowOptions.maxCallWindow = std::min<std::size_t>(4, options.maxCallWindow);
        workflowOptions.maxInputMemoryBytes = std::min(options.maxCallInputBytes, options.maxRetainedInputBytes);
        const dcp::YamlReader reader(FLAGS_config);
        reader.Fill("calculation_result_memory_bytes", workflowOptions.maxResultMemoryBytes);
        workflow = std::make_unique<dcp::plugin::AcousticWorkflow>(
            dcp::PluginRelease{
                descriptor.release.pluginId, descriptor.release.version, descriptor.release.packageDigest
            },
            std::move(catalog), workflowOptions
        );
    }
    return dcp::plugin::LoadedPlugin{
        std::move(descriptor), std::make_unique<dcp::plugin::AcousticSectionExecutor>(), std::move(workflow)
    };
}
int Run()
{
    if (!FLAGS_config.empty()) {
        for (const auto* name :
             {"listen_endpoint", "advertise_endpoint", "platform_endpoint", "instance_name", "execution_timeout_ms",
              "shutdown_timeout_ms", "solver_threads"}) {
            if (!gflags::GetCommandLineFlagInfoOrDie(name).is_default) {
                throw std::invalid_argument("config 与单独的公共启动参数不能混用；请在实例 YAML 中修改");
            }
        }
        const dcp::YamlReader reader(FLAGS_config);
        if (gflags::GetCommandLineFlagInfoOrDie("plugin_db").is_default) {
            reader.Fill("plugin_db", FLAGS_plugin_db);
        }
        if (gflags::GetCommandLineFlagInfoOrDie("log_file").is_default) {
            reader.Fill("log_file", FLAGS_log_file);
        }
    }
    if (FLAGS_describe_config) {
        if (FLAGS_config.empty()) {
            throw std::invalid_argument("describe_config 必须指定实例 config");
        }
        const dcp::YamlReader reader(FLAGS_config);
        const auto options = dcp::plugin::ReadPluginProcessOptions(reader);
        if (options.enabledOperations.empty() ||
            std::find(options.enabledOperations.begin(), options.enabledOperations.end(), "calculate") !=
                options.enabledOperations.end()) {
            static_cast<void>(dcp::plugin::ReadAcousticDataCatalog(reader, FLAGS_config));
        }
        std::cout << nlohmann::json{{"instance_name", options.instanceName},
                                    {"endpoint", options.advertiseEndpoint},
                                    {"platform_endpoint", options.platformEndpoint},
                                    {"enabled_operations", options.enabledOperations},
                                    {"shutdown_timeout_ms", options.shutdownTimeout.count()},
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
                 {"input_schema", operation.input.id},
                 {"output_schema", operation.output.id}}
            );
        }
        std::cout << nlohmann::json{{"plugin_id", descriptor.release.pluginId},
                                    {"display_name", descriptor.metadata.displayName},
                                    {"source", "builtin"},
                                    {"adapter", ""},
                                    {"version", descriptor.release.version},
                                    {"package_digest", descriptor.release.packageDigest},
                                    {"operations", std::move(operations)},
                                    {"limits",
                                     {{"max_running", limits.maxRunning},
                                      {"max_queued", limits.maxQueued},
                                      {"max_queued_bytes", limits.maxQueuedBytes},
                                      {"max_input_bytes", limits.maxInputBytes},
                                      {"max_result_bytes", limits.maxResultBytes}}}}
                         .dump()
                  << '\n';
        return 0;
    }
    if (FLAGS_plugin_db.empty()) {
        throw std::invalid_argument("必须指定 schema 6 的 plugin_db");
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
                                    {"package_digest", release.release.packageDigest},
                                    {"source", "builtin"}}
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
        options.executionTimeout = std::chrono::milliseconds(FLAGS_execution_timeout_ms);
        options.shutdownTimeout = std::chrono::milliseconds(FLAGS_shutdown_timeout_ms);
    }
    if (options.allowedThreads > 8) {
        throw std::invalid_argument("solver_threads 必须在 1 至 8 范围内");
    }
    options.operationCapabilities = {
        {std::string(dcp::acoustic::kCalculateOperation), dcp::acoustic::kMaxCalculationRequestBytes,
         dcp::acoustic::kMaxCalculationResultBytes},
        {std::string(dcp::acoustic::kSolveSectionOperation), dcp::acoustic::kMaxSectionMessageBytes,
         dcp::acoustic::kMaxSectionResultBytes}
    };
    dcp::plugin::ValidatePluginProcessOptions(options);
    brpc::FLAGS_max_body_size = 512ULL * 1024 * 1024;
    dcp::log::Init({}, FLAGS_log_file);
    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });
    {
        auto loader = [descriptor = std::move(descriptor), loadingOptions = options](std::string& failure) {
            return Load(descriptor, loadingOptions, failure);
        };
        dcp::plugin::PluginHostApp app(std::move(options), std::move(loader));
        dcp::plugin::HostProcessExitGuard exitGuard(app.ShutdownSignal());
        if (!app.Start(error)) {
            std::cerr << error << '\n';
            return 1;
        }
        const bool healthy = app.RunUntilAskedToQuit();
        if (!app.Stop()) {
            dcp::plugin::HostProcessExitGuard::Fail();
        }
        if (!healthy) {
            return 2;
        }
    }
    dcp::log::Shutdown();
    return 0;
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

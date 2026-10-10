/** @file ModelMain.cpp
 * @brief 外部 Model 包的正式 v6 插件进程入口。
 */
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <brpc/server.h>
#include <gflags/gflags.h>
#include <nlohmann/json.hpp>

#include "ModelExecutor.h"
#include "ModelPackage.h"
#include "infra/config/YamlReader.h"
#include "infra/log/Log.h"
#include "infra/log/LogConfig.h"
#include "plugins/framework/PluginDefinition.h"
#include "plugins/framework/application/HostProcessExitGuard.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/application/PluginIdentityResolver.h"

DEFINE_string(model_dir, "", "外部模型包目录，含 model_info.json 和 lib/");
DEFINE_string(config, "", "实例 YAML 文件；公共启动参数从此文件读取，路径相对启动工作目录");
DEFINE_bool(describe_config, false, "校验实例配置并输出运维字段，随后退出");
DEFINE_string(plugin_db, "", "schema 6 插件静态身份目录文件");
DEFINE_bool(inspect, false, "检查包元数据并输出实际摘要，供显式登记使用");
DEFINE_bool(verify, false, "验证已登记身份、发布摘要和动态库 ABI，随后退出");
DEFINE_string(listen_endpoint, "", "本实例监听的固定 endpoint");
DEFINE_string(advertise_endpoint, "", "Platform 执行节点可连接的本实例 endpoint");
DEFINE_string(platform_endpoint, "", "接收登记和续租的 Platform 执行节点 endpoint");
DEFINE_string(instance_name, "", "运维实例展示名，缺失时使用 plugin_id");
DEFINE_uint64(rpc_threads, 4, "RPC 服务线程数");
DEFINE_int64(max_running, -1, "执行槽上限，-1 继承包声明；只能降低");
DEFINE_int64(max_queued, -1, "排队数量上限，-1 继承声明，0 禁止排队");
DEFINE_int64(max_queued_bytes, -1, "排队输入总字节上限，-1 继承声明");
DEFINE_int64(max_input_bytes, -1, "单次输入上限，-1 继承声明");
DEFINE_int64(max_result_bytes, -1, "单次结果上限，-1 继承声明");
DEFINE_int64(execution_timeout_ms, 120000, "实际执行的故障看门狗期限，0 禁用；独立于每次调用期限");
DEFINE_int64(shutdown_timeout_ms, 5000, "停止排空期限");
DEFINE_int64(heartbeat_interval_ms, 5000, "登记续租周期");
DEFINE_int64(registration_timeout_ms, 3000, "单次登记控制面 RPC 期限");
DEFINE_string(log_file, "./logs/model.log", "运行日志文件路径");

namespace {
using dcp::plugin::LoadedPlugin;
using dcp::plugin::ModelPackage;
using nlohmann::json;

std::optional<std::size_t> ReadLimit(std::int64_t value)
{
    if (value == -1) {
        return std::nullopt;
    }
    if (value < 0 || static_cast<std::uint64_t>(value) > std::numeric_limits<std::size_t>::max()) {
        throw std::invalid_argument("容量覆盖仅支持 -1 或本平台非负字节/数量范围");
    }
    return static_cast<std::size_t>(value);
}

json PackageDescription(const ModelPackage& package)
{
    return {
        {"source", "external"},
        {"adapter", "model"},
        {"external_name", package.externalName},
        {"external_version", package.externalVersion},
        {"display_name", package.externalName},
        {"version", package.externalVersion},
        {"package_digest", package.packageDigest},
        {"runtime_version", package.runtimeVersion},
        {"abi", package.abi == dcp::plugin::ModelAbi::kStringRef ? "string_ref" : "cstr"},
        {"limits",
         {{"max_running", package.maxRunning},
          {"max_queued", package.maxQueued},
          {"max_input_bytes", package.maxPayloadBytes},
          {"max_result_bytes", package.maxResultBytes}}}
    };
}

std::optional<LoadedPlugin> LoadModel(
    const std::filesystem::path& modelDirectory, const std::filesystem::path& databasePath, std::string& error
)
{
    auto package = ModelPackage::Read(modelDirectory, error);
    if (!package) {
        return std::nullopt;
    }
    const dcp::plugin::PluginIdentityResolver resolver(databasePath);
    auto identity = resolver.ResolveModel(package->externalName, package->externalVersion, package->packageDigest);
    if (identity.status != dcp::plugin::IdentityResolveStatus::kFound || !identity.release) {
        error = "Model 发布身份解析失败：" + identity.message;
        return std::nullopt;
    }
    auto& release = *identity.release;
    dcp::plugin::PluginDefinition descriptor;
    descriptor.release.pluginId = std::move(release.pluginId);
    descriptor.metadata.displayName = std::move(release.displayName);
    descriptor.metadata.source = release.source;
    descriptor.metadata.adapter = std::move(release.adapter);
    descriptor.release.version = std::move(release.version);
    descriptor.release.packageDigest = std::move(release.packageDigest);
    descriptor.operations = {{"model.invoke", {"model.json", 1}, {"model.json", 1}}};
    descriptor.limits.maxRunning = package->maxRunning;
    descriptor.limits.maxQueued = package->maxQueued;
    descriptor.limits.maxInputBytes = package->maxPayloadBytes;
    descriptor.limits.maxResultBytes = package->maxResultBytes;
    auto executor = dcp::plugin::ModelExecutor::Load(*package, error);
    if (!executor) {
        return std::nullopt;
    }
    return LoadedPlugin{std::move(descriptor), std::move(executor)};
}

dcp::plugin::PluginProcessOptions ProcessOptions()
{
    if (!FLAGS_config.empty()) {
        return dcp::plugin::ReadPluginProcessOptions(dcp::YamlReader(FLAGS_config));
    }
    dcp::plugin::PluginProcessOptions options;
    options.listenEndpoint = FLAGS_listen_endpoint;
    options.advertiseEndpoint = FLAGS_advertise_endpoint;
    options.platformEndpoint = FLAGS_platform_endpoint;
    options.instanceName = FLAGS_instance_name;
    if (FLAGS_rpc_threads > std::numeric_limits<std::size_t>::max()) {
        throw std::invalid_argument("RPC 线程数超出本平台范围");
    }
    options.rpcThreads = static_cast<std::size_t>(FLAGS_rpc_threads);
    options.executionTimeout = std::chrono::milliseconds(FLAGS_execution_timeout_ms);
    options.shutdownTimeout = std::chrono::milliseconds(FLAGS_shutdown_timeout_ms);
    options.heartbeatInterval = std::chrono::milliseconds(FLAGS_heartbeat_interval_ms);
    options.registrationTimeout = std::chrono::milliseconds(FLAGS_registration_timeout_ms);
    options.maxRunning = ReadLimit(FLAGS_max_running);
    options.maxQueued = ReadLimit(FLAGS_max_queued);
    options.maxQueuedBytes = ReadLimit(FLAGS_max_queued_bytes);
    options.maxInputBytes = ReadLimit(FLAGS_max_input_bytes);
    options.maxResultBytes = ReadLimit(FLAGS_max_result_bytes);
    return options;
}

int Run()
{
    if (!FLAGS_config.empty()) {
        for (const auto* name :
             {"listen_endpoint", "advertise_endpoint", "platform_endpoint", "instance_name", "execution_timeout_ms",
              "shutdown_timeout_ms", "rpc_threads", "max_running", "max_queued", "max_queued_bytes", "max_input_bytes",
              "max_result_bytes", "heartbeat_interval_ms", "registration_timeout_ms"}) {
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
        if (gflags::GetCommandLineFlagInfoOrDie("model_dir").is_default) {
            reader.Fill("model_dir", FLAGS_model_dir);
        }
    }
    if (FLAGS_describe_config) {
        if (FLAGS_config.empty()) {
            throw std::invalid_argument("describe_config 必须指定实例 config");
        }
        const auto options = dcp::plugin::ReadPluginProcessOptions(dcp::YamlReader(FLAGS_config));
        std::cout << nlohmann::json{{"instance_name", options.instanceName},
                                    {"endpoint", options.advertiseEndpoint},
                                    {"platform_endpoint", options.platformEndpoint},
                                    {"shutdown_timeout_ms", options.shutdownTimeout.count()},
                                    {"log_file", FLAGS_log_file}}
                         .dump()
                  << '\n';
        return 0;
    }
    if (FLAGS_model_dir.empty() || (FLAGS_inspect && FLAGS_verify)) {
        std::cerr << "必须指定 model_dir，inspect 与 verify 不能同时使用\n";
        return 1;
    }
    const std::filesystem::path directory(FLAGS_model_dir);
    std::string error;
    if (FLAGS_inspect) {
        const auto package = ModelPackage::Read(directory, error);
        if (!package) {
            std::cerr << error << '\n';
            return 1;
        }
        std::cout << PackageDescription(*package).dump() << '\n';
        return 0;
    }
    if (FLAGS_plugin_db.empty()) {
        std::cerr << "服务或 verify 模式必须指定 schema 6 的 plugin_db\n";
        return 1;
    }
    const std::filesystem::path database(FLAGS_plugin_db);
    if (FLAGS_verify) {
        const auto loaded = LoadModel(directory, database, error);
        if (!loaded) {
            std::cerr << error << '\n';
            return 1;
        }
        const auto& descriptor = loaded->descriptor;
        std::cout << json{{"valid", true},
                          {"plugin_id", descriptor.release.pluginId},
                          {"version", descriptor.release.version},
                          {"package_digest", descriptor.release.packageDigest},
                          {"adapter", descriptor.metadata.adapter}}
                         .dump()
                  << '\n';
        return 0;
    }
    auto options = ProcessOptions();
    dcp::plugin::ValidatePluginProcessOptions(options);
    // 启动监听前固定本进程传输预算；具体请求仍受实例和调用的字节上限约束。
    constexpr std::uint64_t kRpcMaxBodyBytes = 512ULL * 1024 * 1024;
    brpc::FLAGS_max_body_size = kRpcMaxBodyBytes;
    dcp::log::Init({}, FLAGS_log_file);
    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });
    {
        dcp::plugin::PluginHostApp app(std::move(options), [directory, database](std::string& failure) {
            return LoadModel(directory, database, failure);
        });
        // 首次启动的回滚也可能需要排空实际调用，因此在 Start 之前挂接退出保障。
        dcp::plugin::HostProcessExitGuard exitGuard(app.ShutdownSignal());
        if (!app.Start(error)) {
            ERRLOG("Model 插件启动失败：%s", error.c_str());
            return 1;
        }
        const auto status = app.Status();
        if (status) {
            INFOLOG(
                "Model 插件已启动：plugin_id=%s version=%s instance_id=%s", status->descriptor.release.pluginId.c_str(),
                status->descriptor.release.version.c_str(), status->instanceId.c_str()
            );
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
    gflags::SetUsageMessage("外部 Model v6 插件：先 inspect 并登记实际摘要，再 verify 或启动服务。");
    gflags::ParseCommandLineFlags(&argc, &argv, true);
    try {
        return Run();
    } catch (const std::exception& error) {
        std::cerr << "Model 进程失败：" << error.what() << '\n';
        dcp::log::Shutdown();
        return 1;
    }
}

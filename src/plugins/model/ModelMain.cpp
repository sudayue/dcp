/** @file ModelMain.cpp
 * @brief 外部 Model 包的正式 v11 插件进程入口。
 */
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <gflags/gflags.h>
#include <nlohmann/json.hpp>

#include "ModelContract.h"
#include "ModelExecutor.h"
#include "ModelPackage.h"
#include "contracts/PluginContract.h"
#include "infra/config/YamlReader.h"
#include "infra/log/Log.h"
#include "infra/log/LogConfig.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/application/PluginIdentityResolver.h"
#include "plugins/framework/application/PluginProcessMain.h"

DEFINE_string(plugin_id, "", "权威目录中明确选择的 Model 组合身份");
DEFINE_string(model_dir, "", "外部模型包目录，含 model_info.json 和 lib/");
DEFINE_string(config, "", "实例 YAML 文件；公共启动参数从此文件读取，路径相对启动工作目录");
DEFINE_bool(describe_config, false, "校验实例配置并输出运维字段，随后退出");
DEFINE_string(plugin_db, "", "schema 8 插件静态身份目录文件");
DEFINE_bool(inspect, false, "检查包元数据并输出实际摘要，供显式登记使用");
DEFINE_bool(verify, false, "验证已登记身份、发布摘要和动态库 ABI，随后退出");
DEFINE_string(listen_endpoint, "", "本实例监听的固定 endpoint");
DEFINE_string(advertise_endpoint, "", "Platform 执行节点可连接的本实例 endpoint");
DEFINE_string(platform_endpoint, "", "接收登记和续租的 Platform 执行节点 endpoint");
DEFINE_string(instance_name, "", "运维实例展示名，缺失时使用 plugin_id");
DEFINE_int64(max_running, -1, "执行槽上限，-1 继承包声明；只能降低");
DEFINE_string(log_file, "plugins/model/logs/model.log", "运行日志文件路径");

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
          {"max_input_size", package.maxPayloadSize},
          {"max_result_size", package.maxResultSize}}}
    };
}

std::optional<LoadedPlugin> LoadModel(
    const std::filesystem::path& modelDirectory, const std::filesystem::path& databasePath, const std::string& pluginId,
    std::string& error
)
{
    auto package = ModelPackage::Read(modelDirectory, error);
    if (!package) {
        return std::nullopt;
    }
    const dcp::plugin::PluginIdentityResolver resolver(databasePath);
    if (package->declaredIdentity && *package->declaredIdentity != pluginId) {
        error = "Model 包声明与明确选择的目录组合身份不一致";
        return std::nullopt;
    }
    auto identity = resolver.Resolve(pluginId, package->externalVersion, package->packageDigest);
    if (identity.status != dcp::plugin::IdentityResolveStatus::kFound || !identity.release) {
        error = "Model 发布身份解析失败：" + identity.message;
        return std::nullopt;
    }
    auto& release = *identity.release;
    dcp::PluginDefinition descriptor;
    descriptor.release.pluginId = std::move(release.pluginId);
    descriptor.displayName = std::move(release.displayName);
    descriptor.release.version = std::move(release.version);
    descriptor.release.packageDigest = std::move(release.packageDigest);
    descriptor.operations = {
        {std::string(dcp::plugin::kModelOperation), dcp::plugin::ModelEncoding(), dcp::plugin::ModelEncoding()}
    };
    descriptor.limits.maxRunning = package->maxRunning;
    descriptor.limits.maxQueued = package->maxQueued;
    descriptor.limits.maxInputSize = package->maxPayloadSize;
    descriptor.limits.maxResultSize = package->maxResultSize;
    auto executor = dcp::plugin::ModelExecutor::Load(*package, error);
    if (!executor) {
        return std::nullopt;
    }
    return LoadedPlugin{std::move(descriptor), std::move(executor)};
}

dcp::plugin::PluginProcessOptions ProcessOptions()
{
    if (!FLAGS_config.empty()) {
        return dcp::plugin::ReadPluginProcessOptions(dcp::YamlReader(FLAGS_config), "plugins/model/data/cache");
    }
    dcp::plugin::PluginProcessOptions options;
    options.payloadDirectory = "plugins/model/data/cache";
    options.listenEndpoint = FLAGS_listen_endpoint;
    options.advertiseEndpoint = FLAGS_advertise_endpoint;
    options.platformEndpoint = FLAGS_platform_endpoint;
    options.instanceName = FLAGS_instance_name;
    options.maxRunning = ReadLimit(FLAGS_max_running);
    return options;
}

int Run()
{
    if (!FLAGS_config.empty()) {
        dcp::plugin::ApplyPluginProcessConfig(
            FLAGS_config,
            {"listen_endpoint", "advertise_endpoint", "platform_endpoint", "instance_name", "max_running"},
            FLAGS_plugin_db, FLAGS_log_file
        );
        const dcp::YamlReader reader(FLAGS_config);
        static_cast<void>(dcp::log::LoadLogConfig(reader));
        if (gflags::GetCommandLineFlagInfoOrDie("plugin_id").is_default) {
            reader.Fill("plugin_id", FLAGS_plugin_id);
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
                                    {"plugin_id", FLAGS_plugin_id},
                                    {"endpoint", options.advertiseEndpoint},
                                    {"platform_endpoint", options.platformEndpoint},
                                    {"shutdown_timeout", options.shutdownTimeout.count()},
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
        auto description = PackageDescription(*package);
        if (!FLAGS_plugin_id.empty()) {
            const std::string pluginId(FLAGS_plugin_id);
            if (package->declaredIdentity && *package->declaredIdentity != pluginId) {
                throw std::invalid_argument("Model 包声明与明确选择的目录组合身份不一致");
            }
            description["plugin_id"] = pluginId;
        }
        std::cout << description.dump() << '\n';
        return 0;
    }
    if (FLAGS_plugin_db.empty()) {
        std::cerr << "服务或 verify 模式必须指定 schema 8 的 plugin_db\n";
        return 1;
    }
    const std::string pluginId(FLAGS_plugin_id);
    const std::filesystem::path database(FLAGS_plugin_db);
    if (FLAGS_verify) {
        const auto loaded = LoadModel(directory, database, pluginId, error);
        if (!loaded) {
            std::cerr << error << '\n';
            return 1;
        }
        const auto& descriptor = loaded->descriptor;
        std::cout << json{{"valid", true},
                          {"plugin_id", descriptor.release.pluginId},
                          {"version", descriptor.release.version},
                          {"package_digest", descriptor.release.packageDigest},
                          {"adapter", "model"}}
                         .dump()
                  << '\n';
        return 0;
    }
    auto options = ProcessOptions();
    dcp::plugin::ValidatePluginProcessOptions(options);
    return dcp::plugin::RunPluginProcess(
        std::move(options),
        [directory, database, pluginId](std::string& failure) {
            return LoadModel(directory, database, pluginId, failure);
        },
        FLAGS_log_file
    );
}

}  // namespace

int main(int argc, char** argv)
{
    gflags::SetUsageMessage("外部 Model v11 插件：先 inspect 并登记实际摘要，再 verify 或启动服务。");
    gflags::ParseCommandLineFlags(&argc, &argv, true);
    try {
        return Run();
    } catch (const std::exception& error) {
        std::cerr << "Model 进程失败：" << error.what() << '\n';
        dcp::log::Shutdown();
        return 1;
    }
}

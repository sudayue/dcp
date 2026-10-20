/** @file ModelMain.cpp
 * @brief 外部 Model 包的正式 v12 插件进程入口。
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
#include "ModelPackage.h"
#include "ModelPlugin.h"
#include "contracts/PluginContract.h"
#include "infra/log/Log.h"
#include "plugins/framework/api/PluginExecutionConfig.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/application/PluginIdentityResolver.h"
#include "plugins/framework/application/PluginProcessMain.h"

DEFINE_string(model_dir, "", "外部模型包目录，含 model_info.json 和 lib/");
DEFINE_string(plugin_db, "", "schema 10 插件静态身份目录文件");
DEFINE_bool(inspect, false, "读取包元数据并匹配静态目录，输出实际身份摘要后退出");
DEFINE_bool(verify, false, "验证自动匹配的身份和动态库 ABI，随后退出");
DEFINE_string(listen_endpoint, "", "本实例监听的固定 endpoint");
DEFINE_string(advertise_endpoint, "", "Platform 执行节点可连接的本实例 endpoint");
DEFINE_string(platform_endpoint, "", "接收登记和续租的 Platform 执行节点 endpoint");
DEFINE_string(instance_name, "", "运维实例展示名，缺失时使用 plugin_id");
DEFINE_int64(max_running, -1, "执行槽上限，-1 继承包声明；只能降低");
DEFINE_string(log_file, "plugins/model/logs/model.log", "运行日志文件路径");
DEFINE_string(payload_directory, "plugins/model/data/cache", "本实例临时载荷缓存目录");

namespace {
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

json PackageDescription(const ModelPackage& package, const dcp::plugin::PluginReleaseIdentity& release)
{
    return {
        {"adapter", "model"},
        {"plugin_id", release.pluginId},
        {"function_type", release.functionType},
        {"model_id", release.modelId},
        {"external_name", package.externalName},
        {"external_version", package.externalVersion},
        {"display_name", release.displayName},
        {"version", release.version},
        {"runtime_version", package.runtimeVersion},
        {"abi", package.abi == dcp::plugin::ModelAbi::kStringRef ? "string_ref" : "cstr"},
        {"limits",
         {{"max_running", package.maxRunning},
          {"max_queued", package.maxQueued},
          {"max_input_size", package.maxPayloadSize},
          {"max_result_size", package.maxResultSize}}}
    };
}

std::optional<dcp::plugin::PluginReleaseIdentity> ResolvePackage(
    const ModelPackage& package, const std::filesystem::path& databasePath, std::string& error
)
{
    auto identity = dcp::plugin::ResolveModelRelease(
        databasePath, {package.functionType, package.externalName, package.externalVersion}
    );
    if (identity.status != dcp::plugin::IdentityResolveStatus::kFound || !identity.release) {
        error = "Model 发布身份解析失败：" + identity.message;
        return std::nullopt;
    }
    if (package.declaredIdentity && *package.declaredIdentity != identity.release->pluginId) {
        error = "Model 包可选 id 与自动匹配的目录组合身份不一致";
        return std::nullopt;
    }
    return std::move(*identity.release);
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
    auto& release = *identity;
    dcp::PluginRelease selected{std::move(release.pluginId), std::move(release.version)};
    return std::make_unique<dcp::plugin::ModelPlugin>(
        std::move(*package), std::move(selected), std::move(release.displayName)
    );
}

dcp::plugin::PluginProcessOptions ProcessOptions()
{
    dcp::plugin::PluginProcessOptions options;
    options.payloadDirectory = FLAGS_payload_directory;
    options.listenEndpoint = FLAGS_listen_endpoint;
    options.advertiseEndpoint = FLAGS_advertise_endpoint;
    options.platformEndpoint = FLAGS_platform_endpoint;
    options.instanceName = FLAGS_instance_name;
    options.maxRunning = ReadLimit(FLAGS_max_running);
    return options;
}

int Run()
{
    if (FLAGS_model_dir.empty() || FLAGS_plugin_db.empty() || (FLAGS_inspect && FLAGS_verify)) {
        std::cerr << "必须指定 model_dir 和 schema 10 的 plugin_db，inspect 与 verify 不能同时使用\n";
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
    if (FLAGS_verify) {
        auto loaded = CreateModel(directory, database, error);
        if (!loaded) {
            std::cerr << error << '\n';
            return 1;
        }
        dcp::plugin::PluginExecutionConfig configuration;
        if (!loaded->InitializeResources(configuration, error)) {
            std::cerr << error << '\n';
            return 1;
        }
        const auto& contract = loaded->Contract();
        std::cout << json{{"valid", true},
                          {"plugin_id", contract.release.pluginId},
                          {"version", contract.release.version},
                          {"adapter", "model"}}
                         .dump()
                  << '\n';
        return 0;
    }
    auto options = ProcessOptions();
    return dcp::plugin::RunPluginProcess(
        std::move(options),
        [directory, database](std::string& failure) { return CreateModel(directory, database, failure); },
        FLAGS_log_file
    );
}

}  // namespace

int main(int argc, char** argv)
{
    gflags::SetUsageMessage("外部 Model v12 插件：从包元数据匹配静态目录身份，再 inspect、verify 或启动服务。");
    gflags::ParseCommandLineFlags(&argc, &argv, true);
    try {
        return Run();
    } catch (const std::exception& error) {
        std::cerr << "Model 进程失败：" << error.what() << '\n';
        dcp::log::Shutdown();
        return 1;
    }
}

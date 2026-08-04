/**
 * @file PluginHostMain.cpp
 * @brief 框架插件宿主进程入口（dcp_plugin_host）
 *
 * 薄入口：解析参数、加载共享配置、应用 CLI 覆盖、初始化日志并驱动 App 生命周期。
 */

#include <charconv>
#include <csignal>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include <brpc/server.h>

#include "Config/YamlReader.h"
#include "Log/Log.h"
#include "plugins/Core/PluginProcessConfig.h"
#include "plugins/Host/App/PluginHostApp.h"

namespace fs = std::filesystem;

namespace {

std::string ReadOption(int argc, char* argv[], int firstOption, std::string_view prefix)
{
    for (int index = firstOption; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument.rfind(prefix, 0) == 0) {
            return argument.substr(prefix.size());
        }
    }
    return "";
}

}  // namespace

int main(int argc, char* argv[])
{
    if (argc < 4) {
        ERRLOG(
            "用法: %s <listen_endpoint> <startup_notify_fd> <plugin_dir> [legacy_library] "
            "--plugin_db=<path> [--config=<path>] [--advertise=<endpoint>] [--worker_endpoint=<endpoint>]",
            argc > 0 ? argv[0] : "dcp_plugin_host");
        return 1;
    }

    // C06 起动态库路径由 HostExecutor 从 package_dir/plugin.yaml 解析。
    // argv[4] 仅为兼容旧部署命令保留，不再参与业务配置；新命令从 argv[4] 开始直接使用 --option。
    const int firstOption = argc > 4 && std::string_view(argv[4]).rfind("--", 0) != 0 ? 5 : 4;

    dcp::PluginProcessConfig processConfig;
    std::string configPath = dcp::ParseConfigPath(argc, argv, "config/dcp.yaml");
    if (!fs::exists(configPath) && configPath == "config/dcp.yaml" && fs::exists("/opt/dcp/conf/dcp.yaml")) {
        configPath = "/opt/dcp/conf/dcp.yaml";
    }
    if (fs::exists(configPath)) {
        try {
            processConfig = dcp::LoadPluginProcessConfig(configPath);
        } catch (const std::exception& error) {
            ERRLOG("PluginHost 配置加载失败: %s", error.what());
            return 1;
        }
    }

    // CLI/实例参数只覆盖明确提供的字段；共享 YAML 提供其余默认值。
    processConfig.listenEndpoint = argv[1];
    processConfig.packageDir = argv[3];
    const std::string pluginDbPath = ReadOption(argc, argv, firstOption, "--plugin_db=");
    if (!pluginDbPath.empty()) {
        processConfig.pluginDbPath = pluginDbPath;
    }
    if (processConfig.pluginDbPath.empty()) {
        ERRLOG("必须通过 --plugin_db=<path> 或 plugin.db_path 提供插件权威数据库");
        return 1;
    }
    const std::string advertiseEndpoint = ReadOption(argc, argv, firstOption, "--advertise=");
    processConfig.advertiseEndpoint = advertiseEndpoint.empty() ? processConfig.listenEndpoint : advertiseEndpoint;
    const std::string workerEndpoint = ReadOption(argc, argv, firstOption, "--worker_endpoint=");
    if (!workerEndpoint.empty()) {
        processConfig.workerEndpoint = workerEndpoint;
    }

    int startupNotifyFd = -1;
    const std::string_view startupNotifyArgument(argv[2]);
    const auto parsedFd =
        std::from_chars(startupNotifyArgument.data(), startupNotifyArgument.data() + startupNotifyArgument.size(),
                        startupNotifyFd);
    if (parsedFd.ec != std::errc{} || parsedFd.ptr != startupNotifyArgument.data() + startupNotifyArgument.size() ||
        startupNotifyFd < -1) {
        ERRLOG("startup_notify_fd 无效: %s", argv[2]);
        return 1;
    }
    dcp::log::Init(processConfig.logging, "./logs/plugin_host.log");
    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });

    dcp::PluginHostAppOptions appOptions;
    appOptions.process = std::move(processConfig);
    appOptions.startupNotifyFd = startupNotifyFd;
    dcp::PluginHostApp app(std::move(appOptions));
    if (!app.Start()) {
        ERRLOG("PluginHost 启动失败");
        dcp::log::Shutdown();
        return 1;
    }

    app.RunUntilAskedToQuit();
    app.Stop();
    dcp::log::Shutdown();
    return 0;
}

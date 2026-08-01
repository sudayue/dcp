/**
 * @file PluginHostMain.cpp
 * @brief 框架插件宿主进程入口（dcp_plugin_host）
 *
 * 薄入口：解析参数 → 加载配置 → 创建 App → Start → RunUntilAskedToQuit → Stop
 */

#include <csignal>
#include <filesystem>
#include <string>
#include <string_view>

#include <brpc/controller.h>

#include "Config/YamlReader.h"
#include "Log/Log.h"
#include "plugins/Core/PluginProcessConfig.h"
#include "plugins/Host/App/PluginHostApp.h"

namespace fs = std::filesystem;

int main(int argc, char* argv[])
{
    if (argc < 5) {
        ERRLOG(
            "用法: %s <listen_endpoint> <startup_notify_fd> <plugin_dir> <library> "
            "--plugin_db=<path> [--config=<path>]",
            argc > 0 ? argv[0] : "dcp_plugin_host");
        return 1;
    }

    dcp::PluginHostAppOptions appOptions;
    appOptions.listenEndpoint = argv[1];
    appOptions.startupNotifyFd = std::stoi(argv[2]);
    appOptions.pluginDir = argv[3];

    for (int argumentIndex = 5; argumentIndex < argc; ++argumentIndex) {
        const std::string argument = argv[argumentIndex];
        constexpr std::string_view kPluginDatabasePrefix = "--plugin_db=";
        if (argument.rfind(kPluginDatabasePrefix, 0) == 0) {
            appOptions.pluginDbPath = argument.substr(kPluginDatabasePrefix.size());
        }
    }
    if (appOptions.pluginDbPath.empty()) {
        ERRLOG("必须通过 --plugin_db=<path> 提供插件权威数据库");
        return 1;
    }

    std::string configPath = dcp::ParseConfigPath(argc, argv, "config/dcp.yaml");
    if (!fs::exists(configPath) && configPath == "config/dcp.yaml" && fs::exists("/opt/dcp/conf/dcp.yaml")) {
        configPath = "/opt/dcp/conf/dcp.yaml";
    }
    dcp::PluginProcessConfig processConfig;
    if (fs::exists(configPath)) {
        try {
            processConfig = dcp::LoadPluginProcessConfig(configPath);
        } catch (const std::exception& error) {
            ERRLOG("PluginHost 配置加载失败: %s", error.what());
            return 1;
        }
    }
    dcp::log::Init(processConfig.logging, "./logs/plugin_host.log");

    if (processConfig.workerEndpoint.has_value()) {
        appOptions.workerEndpoint = *processConfig.workerEndpoint;
    }

    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });

    dcp::PluginHostApp app(appOptions);
    if (!app.Start()) {
        ERRLOG("PluginHost 启动失败");
        return 1;
    }

    app.RunUntilAskedToQuit();
    app.Stop();
    dcp::log::Shutdown();
    return 0;
}

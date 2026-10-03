/**
 * @file StandaloneMain.cpp
 * @brief 单机模式进程入口
 *
 * 薄入口：加载配置 → 创建 App → Start → RunUntilAskedToQuit → Stop
 */

#include <csignal>
#include <filesystem>

#include <brpc/controller.h>

#include "Config/YamlReader.h"
#include "Log/Log.h"
#include "Log/LogConfig.h"
#include "standalone/App/StandaloneApp.h"
#include "standalone/App/StandaloneConfig.h"

namespace fs = std::filesystem;

int main(int argc, char* argv[])
{
    std::string configPath = dcp::ParseConfigPath(argc, argv, "config/dcp.yaml");

    dcp::StandaloneProcessConfig processConfig;
    if (!configPath.empty() && fs::exists(configPath)) {
        try {
            processConfig = dcp::LoadStandaloneProcessConfig(configPath);
        } catch (const std::exception& error) {
            ERRLOG("Standalone 配置加载失败: %s", error.what());
            return 1;
        }
    }

    dcp::log::Init(processConfig.logging, "./logs/standalone.log");

    dcp::StandaloneApp app(processConfig.appOptions);
    if (!app.Start()) {
        ERRLOG("Standalone 启动失败");
        return 1;
    }

    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });
    app.RunUntilAskedToQuit();
    app.Stop();
    INFOLOG("Standalone exited");
    dcp::log::Shutdown();
    return 0;
}

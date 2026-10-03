/**
 * @file MasterMain.cpp
 * @brief Master 进程入口
 *
 * 薄入口：加载配置 → 创建 App → Start → RunUntilAskedToQuit → Stop
 */

#include <csignal>
#include <filesystem>

#include <brpc/controller.h>

#include "Config/YamlReader.h"
#include "Log/Log.h"
#include "Log/LogConfig.h"
#include "master/App/MasterApp.h"
#include "master/App/MasterConfig.h"

namespace fs = std::filesystem;

int main(int argc, char* argv[])
{
    std::string configPath = dcp::ParseConfigPath(argc, argv, "config/dcp.yaml");

    dcp::MasterProcessConfig processConfig;
    if (!configPath.empty() && fs::exists(configPath)) {
        try {
            processConfig = dcp::LoadMasterProcessConfig(configPath);
        } catch (const std::exception& error) {
            ERRLOG("Master 配置加载失败: %s", error.what());
            return 1;
        }
    }

    dcp::log::Init(processConfig.logging, "./logs/master.log");

    dcp::MasterApp app(processConfig.appOptions);
    if (!app.Start()) {
        ERRLOG("Master 启动失败，请检查前序日志");
        return 1;
    }
    INFOLOG(
        "master started. http=0.0.0.0:%d worker_control=0.0.0.0:%d", processConfig.appOptions.port,
        processConfig.appOptions.workerControlPort
    );

    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });
    app.RunUntilAskedToQuit();
    INFOLOG("master stopped.");
    dcp::log::Shutdown();
    return 0;
}

/**
 * @file WorkerMain.cpp
 * @brief Worker 进程入口
 *
 * 薄入口：加载配置 → 创建 App → Start → RunUntilAskedToQuit → Stop
 */

#include <csignal>
#include <filesystem>

#include <brpc/controller.h>

#include "Config/YamlReader.h"
#include "Log/Log.h"
#include "Log/LogConfig.h"
#include "worker/App/WorkerApp.h"
#include "worker/App/WorkerConfig.h"

namespace fs = std::filesystem;

int main(int argc, char* argv[])
{
    std::string configPath = dcp::ParseConfigPath(argc, argv, "config/dcp.yaml");

    dcp::WorkerProcessConfig processConfig;
    if (!configPath.empty() && fs::exists(configPath)) {
        try {
            processConfig = dcp::LoadWorkerProcessConfig(configPath);
        } catch (const std::exception& error) {
            ERRLOG("Worker 配置加载失败: %s", error.what());
            return 1;
        }
    }

    dcp::log::Init(processConfig.logging, "./logs/worker.log");

    dcp::WorkerApp app(processConfig.appOptions);
    if (!app.Start()) {
        ERRLOG(
            "Worker 启动失败：master=%s endpoint=%s", processConfig.appOptions.masterControlAddress.c_str(),
            processConfig.appOptions.workerEndpoint.c_str()
        );
        return 1;
    }
    INFOLOG(
        "worker started. master=%s:%s", processConfig.appOptions.masterControlAddress.c_str(),
        processConfig.appOptions.workerEndpoint.c_str()
    );

    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });
    app.RunUntilAskedToQuit();
    app.Stop();
    INFOLOG("worker stopped.");
    dcp::log::Shutdown();
    return 0;
}

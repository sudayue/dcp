/**
 * @file WorkerMain.cpp
 * @brief Worker 进程入口
 *
 * @section worker_main_config 配置优先级
 *
 * 配置加载优先级（从高到低）：
 * 1. YAML 配置文件 (config/dcp.yaml)
 * 2. 代码默认值 (AppConfig.h)
 *
 * 唯一的 CLI 参数是 --config=<path> 指定 YAML 文件位置。
 */

#include <csignal>
#include <filesystem>

#include <brpc/controller.h>

#include "Config/AppConfig.h"
#include "Log/Log.h"
#include "Log/LogConfig.h"
#include "WorkerApp.h"

namespace fs = std::filesystem;

int main(int argc, char* argv[])
{
    // 步骤 1：解析 --config 路径
    std::string configPath = dcp::ParseConfigPath(argc, argv, "config/dcp.yaml");

    // 步骤 2：加载 YAML 配置（仅加载可配置字段，路径类由结构体默认值固定）
    dcp::AppConfig appConfig;
    if (!configPath.empty() && fs::exists(configPath)) {
        appConfig.LoadFromFile(configPath);
    }

    // 初始化日志（等级 + 终端/文件输出），后续日志按此配置
    dcp::log::Init(appConfig.logging, "./logs/worker.log");

    // 步骤 3：构建 Options
    dcp::WorkerApp::Options options;
    options.masterControlAddress = appConfig.worker.masterControlAddress;
    options.workerEndpoint = appConfig.worker.endpoint;
    options.maxConcurrency = appConfig.worker.maxConcurrency;
    options.pluginDatabasePath = appConfig.worker.pluginDatabasePath;
    options.allowedPluginEndpointHosts = appConfig.worker.allowedPluginEndpointHosts;
    options.pluginRegistrationSecret = appConfig.pluginSecurity.registrationSecret;

    // 步骤 4：创建并启动 WorkerApp
    dcp::WorkerApp app(options);
    if (!app.Start()) {
        ERRLOG("worker start failed. master=%s:%s", options.masterControlAddress.c_str(),
               options.workerEndpoint.c_str());
        return 1;
    }
    INFOLOG("worker started. master=%s:%s", options.masterControlAddress.c_str(), options.workerEndpoint.c_str());

    // brpc 的 RunUntilAskedToQuit 默认仅处理 SIGINT；为 SIGTERM 接入同一优雅退出路径
    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });
    app.RunUntilAskedToQuit();
    app.Stop();
    INFOLOG("worker stopped.");
    dcp::log::Shutdown();
    return 0;
}

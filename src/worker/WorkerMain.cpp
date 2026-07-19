/**
 * @file WorkerMain.cpp
 * @brief Worker 进程入口
 *
 * @section worker_main_config 配置优先级
 *
 * 配置加载优先级（从高到低）：
 * 1. YAML 配置文件 (config/dcp.yaml)
 * 2. WorkerApp::Options 代码默认值
 *
 * 唯一的 CLI 参数是 --config=<path> 指定 YAML 文件位置。
 */

#include <csignal>
#include <filesystem>

#include <brpc/controller.h>

#include "Config/YamlReader.h"
#include "Log/Log.h"
#include "Log/LogConfig.h"
#include "WorkerApp.h"
#include "WorkerConfig.h"

namespace fs = std::filesystem;

int main(int argc, char* argv[])
{
    // 步骤 1：解析 --config 路径
    std::string configPath = dcp::ParseConfigPath(argc, argv, "config/dcp.yaml");

    // 步骤 2：由 Worker 配置 Adapter 构建类型化选项
    dcp::WorkerProcessConfig processConfig;
    if (!configPath.empty() && fs::exists(configPath)) {
        try {
            processConfig = dcp::LoadWorkerProcessConfig(configPath);
        } catch (const std::exception& error) {
            ERRLOG("Worker 配置加载失败: %s", error.what());
            return 1;
        }
    }

    // 初始化日志（等级 + 终端/文件输出），后续日志按此配置
    dcp::log::Init(processConfig.logging, "./logs/worker.log");

    // 步骤 3：构建 Options
    dcp::WorkerApp::Options options = processConfig.appOptions;

    // 步骤 4：创建并启动 WorkerApp
    dcp::WorkerApp app(options);
    if (!app.Start()) {
        ERRLOG("Worker 启动失败：master=%s endpoint=%s", options.masterControlAddress.c_str(),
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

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

#include <filesystem>

#include "config/AppConfig.h"
#include "utils/log.h"
#include "WorkerApp.h"

int main(int argc, char* argv[]) {
    // 步骤 1：解析 --config 路径
    std::string configPath = dcp::ParseConfigPath(argc, argv, "config/dcp.yaml");

    // 步骤 2：加载 YAML 配置（仅加载可配置字段，路径类由结构体默认值固定）
    dcp::AppConfig appConfig;
    if (!configPath.empty() && std::filesystem::exists(configPath)) {
        appConfig.LoadFromFile(configPath);
    }

    // 步骤 3：构建 Options（plugin_zip_dir / generic_plugin_path 由安装结构固定，使用默认值）
    dcp::WorkerApp::Options options;
    options.masterAddress = appConfig.worker.masterAddress;
    options.workerEndpoint = appConfig.worker.endpoint;
    options.pluginDir = appConfig.worker.pluginDir;
    options.pluginHostPath = appConfig.worker.pluginHostPath;
    options.maxConcurrency = appConfig.worker.maxConcurrency;

    // 步骤 4：创建并启动 WorkerApp
    dcp::WorkerApp app(options);
    if (!app.Start()) {
        ERRLOG("[DCP] worker start failed. master=%s, endpoint=%s",
               options.masterAddress.c_str(), options.workerEndpoint.c_str());
        return 1;
    }
    INFOLOG("[DCP] worker started. master=%s, endpoint=%s",
            options.masterAddress.c_str(), options.workerEndpoint.c_str());

    app.RunUntilAskedToQuit();
    app.Stop();
    INFOLOG("[DCP] worker stopped.");
    return 0;
}

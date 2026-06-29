/**
 * @file MasterMain.cpp
 * @brief Master 进程入口
 *
 * @section master_main_config 配置优先级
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
#include "MasterApp.h"

namespace fs = std::filesystem;

int main(int argc, char* argv[]) {
    // 步骤 1：解析 --config 路径
    std::string configPath = dcp::ParseConfigPath(argc, argv, "config/dcp.yaml");

    // 步骤 2：加载 YAML 配置（仅加载可配置字段，路径类由结构体默认值固定）
    dcp::AppConfig appConfig;
    if (!configPath.empty() && fs::exists(configPath)) {
        appConfig.LoadFromFile(configPath);
    }

    // 步骤 3：构建启动配置（workersList 等路径由安装结构固定，使用 MasterInitConfig 默认值）
    dcp::MasterAppOptions opts;
    opts.port = appConfig.master.port;
    opts.masterConfig.channel = appConfig.master.channel;
    opts.masterConfig.calculateTimeoutMs = appConfig.master.calculateTimeoutMs;
    opts.masterConfig.maxCompletedJobs = appConfig.master.maxCompletedJobs;

    // 步骤 4：启动 Master
    dcp::MasterApp app(opts);
    if (!app.Start()) {
        ERRLOG("[DCP] master failed to start (check log above for details: "
               "MasterServiceImpl init, AddService, or port in use)");
        return 1;
    }
    INFOLOG("[DCP] master started. listen=0.0.0.0:%d", opts.port);

    app.RunUntilAskedToQuit();
    INFOLOG("[DCP] master stopped.");
    return 0;
}

/**
 * @file StandaloneMain.cpp
 * @brief 单机模式进程入口
 *
 * @section standalone_main_config 配置优先级
 *
 * 配置加载优先级（从高到低）：
 * 1. YAML 配置文件 (config/dcp.yaml)
 * 2. 代码默认值 (AppConfig.h)
 *
 * 唯一的 CLI 参数是 --config=<path> 指定 YAML 文件位置。
 */

#include <filesystem>
#include "config/AppConfig.h"
#include "StandaloneApp.h"
#include "utils/log.h"

namespace fs = std::filesystem;

int main(int argc, char* argv[]) {
    // 步骤 1：解析 --config 路径
    std::string configPath = dcp::ParseConfigPath(argc, argv, "config/dcp.yaml");

    // 步骤 2：加载 YAML 配置（仅加载可配置字段，路径类由 Options 默认值固定）
    dcp::AppConfig appConfig;
    if (!configPath.empty() && fs::exists(configPath)) {
        appConfig.LoadFromFile(configPath);
    }

    // 步骤 3：构建 Options
    dcp::StandaloneApp::Options options;
    options.port = appConfig.standalone.port;
    options.maxCompletedJobs = appConfig.standalone.maxCompletedJobs;
    options.loggingLevel = appConfig.logging.level;
    options.loggingDir = appConfig.logging.dir;

    // catalog_path 相对 dcp.yaml 目录解析为绝对路径（与 PluginHost 侧 FindCatalogFile 一致）
    if (!appConfig.plugin.catalogPath.empty()) {
        fs::path catalogFsPath(appConfig.plugin.catalogPath);
        if (!catalogFsPath.is_absolute()) {
            fs::path configDir = fs::path(configPath).parent_path();
            catalogFsPath = configDir / catalogFsPath;
        }
        if (fs::exists(catalogFsPath)) {
            options.catalogPath = catalogFsPath.string();
        } else {
            WARNLOG("[DCP] catalog not found: %s, scan-time id matching disabled",
                    catalogFsPath.string().c_str());
        }
    }

    // 步骤 4：启动应用
    dcp::StandaloneApp app(options);
    if (!app.Start()) {
        ERRLOG("[DCP] Standalone failed to start");
        return 1;
    }

    app.RunUntilAskedToQuit();
    app.Stop();
    INFOLOG("[DCP] Standalone exited");
    return 0;
}

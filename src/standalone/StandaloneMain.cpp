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

#include <csignal>
#include <filesystem>

#include <brpc/controller.h>

#include "Config/AppConfig.h"
#include "StandaloneApp.h"
#include "Log/Log.h"
#include "Log/LogConfig.h"

namespace fs = std::filesystem;

int main(int argc, char* argv[]) {
    // 步骤 1：解析 --config 路径
    std::string configPath = dcp::ParseConfigPath(argc, argv, "config/dcp.yaml");

    // 步骤 2：加载 YAML 配置（仅加载可配置字段，路径类由 Options 默认值固定）
    dcp::AppConfig appConfig;
    if (!configPath.empty() && fs::exists(configPath)) {
        appConfig.LoadFromFile(configPath);
    }

    // 初始化日志（等级 + 终端/文件输出），后续日志按此配置
    dcp::log::Init(appConfig.logging, "./logs/standalone.log");

    // 步骤 3：构建 Options
    dcp::StandaloneApp::Options options;
    options.port = appConfig.standalone.port;
    options.maxCompletedJobs = appConfig.standalone.maxCompletedJobs;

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

    // brpc 的 RunUntilAskedToQuit 默认仅处理 SIGINT；为 SIGTERM 接入同一优雅退出路径
    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });
    app.RunUntilAskedToQuit();
    app.Stop();
    INFOLOG("[DCP] Standalone exited");
    dcp::log::Shutdown();
    return 0;
}

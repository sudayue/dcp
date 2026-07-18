/**
 * @file MasterMain.cpp
 * @brief Master 进程入口
 *
 * @section master_main_config 配置优先级
 *
 * 配置加载优先级（从高到低）：
 * 1. YAML 配置文件 (config/dcp.yaml)
 * 2. MasterAppOptions 代码默认值
 *
 * 唯一的 CLI 参数是 --config=<path> 指定 YAML 文件位置。
 */

#include <csignal>
#include <filesystem>

#include <brpc/controller.h>

#include "Config/YamlReader.h"
#include "Log/Log.h"
#include "Log/LogConfig.h"
#include "MasterApp.h"
#include "MasterConfig.h"

namespace fs = std::filesystem;

int main(int argc, char* argv[])
{
    // 步骤 1：解析 --config 路径
    std::string configPath = dcp::ParseConfigPath(argc, argv, "config/dcp.yaml");

    // 步骤 2：由 Master 配置 Adapter 构建类型化选项
    dcp::MasterProcessConfig processConfig;
    if (!configPath.empty() && fs::exists(configPath)) {
        try {
            processConfig = dcp::LoadMasterProcessConfig(configPath);
        } catch (const std::exception& error) {
            ERRLOG("Master 配置加载失败: %s", error.what());
            return 1;
        }
    }

    // 初始化日志（等级 + 终端/文件输出），后续日志按此配置
    dcp::log::Init(processConfig.logging, "./logs/master.log");

    // 步骤 3：构建 Master 双端口与作业配置
    dcp::MasterAppOptions opts = processConfig.appOptions;

    // 步骤 4：启动 Master
    dcp::MasterApp app(opts);
    if (!app.Start()) {
        ERRLOG("Master 启动失败，请检查前序日志");
        return 1;
    }
    INFOLOG("master started. http=0.0.0.0:%d worker_control=0.0.0.0:%d", opts.port, opts.workerControlPort);

    // brpc 的 RunUntilAskedToQuit 默认仅处理 SIGINT；为 SIGTERM 接入同一优雅退出路径
    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });
    app.RunUntilAskedToQuit();
    INFOLOG("master stopped.");
    dcp::log::Shutdown();
    return 0;
}

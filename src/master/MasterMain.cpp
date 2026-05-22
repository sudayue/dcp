/**
 * @file MasterMain.cpp
 * @brief Master 进程入口
 *
 * @section master_main_config 配置优先级
 *
 * 配置加载优先级（从高到低）：
 * 1. 命令行 GFlags 参数
 * 2. flagfile 配置文件 (config/master.conf)
 * 3. YAML 配置文件 (config/dcp.yaml)
 * 4. 代码默认值
 */

#include <filesystem>
#include <gflags/gflags.h>

#include "config/AppConfig.h"
#include "utils/log.h"
#include "MasterApp.h"

/// Master 监听端口，默认 8710
DEFINE_int32(port, 8710, "Master listen port");

/// 日志级别
DEFINE_string(logging_level, "INFO", "Log level: INFO, WARNING, ERROR, FATAL");

/// 日志输出目录
DEFINE_string(logging_dir, "./logs", "Log directory");

/// YAML 配置文件路径，设为空字符串可禁用 YAML 加载
DEFINE_string(config, "config/dcp.yaml", "Path to YAML config file");

int main(int argc, char* argv[]) {
    // 步骤 1：先解析 gflags（获取 --config 路径和其他覆盖参数）
    google::SetCommandLineOption("flagfile", "config/master.conf");
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    // 步骤 2：加载 YAML 配置文件作为默认值
    dcp::AppConfig appConfig;
    if (!FLAGS_config.empty() && std::filesystem::exists(FLAGS_config)) {
        appConfig.LoadFromFile(FLAGS_config);
    }

    // 步骤 3：确定最终端口（命令行 > flagfile > YAML > 默认值）
    //         gflags 已解析，若用户未显式设置 port 则使用 YAML 值
    int port = FLAGS_port;
    {
        // 检查 port 是否被用户显式设置（通过命令行或 flagfile）
        // 简单策略：若 YAML 有值且 gflags 为默认值 8710，使用 YAML 值
        google::CommandLineFlagInfo info = google::GetCommandLineFlagInfoOrDie("port");
        if (info.is_default && appConfig.master.port != 8710) {
            port = appConfig.master.port;
        }
    }

    // 步骤 4：创建并启动 MasterApp
    dcp::MasterApp app(port);

    if (!app.Start()) {
        ERRLOG("[DCP] master failed to start (check log above for details: "
               "MasterServiceImpl init, AddService, or port in use)");
        return 1;
    }
    INFOLOG("[DCP] master started. listen=0.0.0.0:%d", port);

    app.RunUntilAskedToQuit();
    INFOLOG("[DCP] master stopped.");
    return 0;
}

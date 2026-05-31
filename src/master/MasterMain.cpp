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
#include "config/ConfigLoader.h"
#include "config/FlagUtils.h"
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
    // 步骤 1：解析 gflags（flagfile + 命令行覆盖）
    google::SetCommandLineOption("flagfile", "config/master.conf");
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    // 步骤 2：加载 YAML 配置作为默认值
    dcp::AppConfig appConfig;
    if (!FLAGS_config.empty() && std::filesystem::exists(FLAGS_config)) {
        appConfig.LoadFromFile(FLAGS_config);
    }

    // 步骤 3：合并配置（YAML 默认值 → gflags 覆盖）
    int port = appConfig.master.port;
    if (dcp::IsFlagUserSet("port", "8710")) {
        port = FLAGS_port;
    }

    // 步骤 4：启动 Master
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

/**
 * @file ManagerMain.cpp
 * @brief Manager 进程入口
 *
 * 配置优先级（从高到低）：
 * 1. 命令行 GFlags
 * 2. YAML 配置文件
 * 3. 代码默认值
 *
 * 使用方式：
 * @code
 * dcp_manager --config=/path/to/manager.yaml --port=8710
 * @endcode
 */

#include <iostream>

#include <gflags/gflags.h>

#include "ManagerApp.h"
#include "config/ConfigLoader.h"

DEFINE_string(config, "./config/manager.yaml", "YAML config file path");
DEFINE_int32(port, 0, "Listen port (0=use config file value)");

int main(int argc, char* argv[]) {
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    dcp::ManagerConfig config;
    try {
        config = dcp::ConfigLoader::LoadManagerConfig(FLAGS_config);
    } catch (const std::exception& e) {
        std::cerr << "[WARN] Failed to load config from " << FLAGS_config
                  << ", using defaults. Error: " << e.what() << std::endl;
    }

    if (FLAGS_port > 0) {
        config.port = FLAGS_port;
    }

    dcp::ManagerApp app(config.port);
    if (!app.Start()) {
        std::cerr << "[DCP] manager failed to start" << std::endl;
        return 1;
    }
    std::cout << "[DCP] manager started. listen=0.0.0.0:" << config.port << std::endl;

    app.RunUntilAskedToQuit();
    std::cout << "[DCP] manager stopped." << std::endl;
    return 0;
}

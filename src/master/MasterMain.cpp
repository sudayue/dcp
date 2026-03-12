/**
 * @file MasterMain.cpp
 * @brief Master 进程入口
 *
 * 配置优先级（从高到低）：
 * 1. 命令行 GFlags
 * 2. flagfile (config/master.conf)
 * 3. 代码默认值
 *
 * 使用方式：
 * @code
 * dcp_master
 * dcp_master --flagfile=config/master.conf --port=8710
 * @endcode
 */

#include <iostream>

#include <gflags/gflags.h>

#include "MasterApp.h"

DEFINE_int32(port, 8710, "Master listen port");
DEFINE_string(logging_level, "INFO", "Log level: INFO, WARNING, ERROR, FATAL");
DEFINE_string(logging_dir, "./logs", "Log directory");

int main(int argc, char* argv[]) {
    google::SetCommandLineOption("flagfile", "config/master.conf");
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    dcp::MasterApp app(FLAGS_port);
    if (!app.Start()) {
        std::cerr << "[DCP] master failed to start" << std::endl;
        return 1;
    }
    std::cout << "[DCP] master started. listen=0.0.0.0:" << FLAGS_port << std::endl;

    app.RunUntilAskedToQuit();
    std::cout << "[DCP] master stopped." << std::endl;
    return 0;
}

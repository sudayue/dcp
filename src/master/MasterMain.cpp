/**
 * @file MasterMain.cpp
 * @brief Master 进程入口
 *
 * Master 进程的主入口点，负责解析命令行参数并启动 Master 服务。
 *
 * @section master_main_config 配置优先级
 *
 * 配置加载优先级（从高到低）：
 * 1. 命令行 GFlags 参数
 * 2. flagfile 配置文件 (config/master.conf)
 * 3. 代码默认值
 *
 * @section master_main_usage 使用方式
 *
 * @code
 * # 使用默认配置启动
 * dcp_master
 *
 * # 指定端口启动
 * dcp_master --port=9000
 *
 * # 使用配置文件启动
 * dcp_master --flagfile=config/master.conf --port=8710
 * @endcode
 *
 * @section master_main_flags GFlags 参数
 *
 * --port：Master 监听端口，默认 8710
 * --logging_level：日志级别，默认 INFO
 * --logging_dir：日志目录，默认 ./logs
 */

#include <iostream>

#include <gflags/gflags.h>

#include "MasterApp.h"

/// Master 监听端口，默认 8710
DEFINE_int32(port, 8710, "Master listen port");

/// 日志级别，可选值：INFO, WARNING, ERROR, FATAL
DEFINE_string(logging_level, "INFO", "Log level: INFO, WARNING, ERROR, FATAL");

/// 日志输出目录
DEFINE_string(logging_dir, "./logs", "Log directory");

/// master_plugin_dir 在 MasterApp.cpp 中定义，供库与测试共用

/**
 * @brief 主函数
 *
 * 执行流程：
 * 1. 加载默认配置文件
 * 2. 解析命令行参数
 * 3. 创建并启动 MasterApp
 * 4. 阻塞等待退出信号
 *
 * @param argc 参数个数
 * @param argv 参数数组
 * @return 0 表示正常退出，1 表示启动失败
 */
int main(int argc, char* argv[]) {
    // 步骤 1：尝试加载默认配置文件
    google::SetCommandLineOption("flagfile", "config/master.conf");

    // 步骤 2：解析命令行参数（覆盖配置文件）
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    // 步骤 3：创建 MasterApp 实例
    dcp::MasterApp app(FLAGS_port);

    // 步骤 4：启动服务
    if (!app.Start()) {
        std::cerr << "[DCP] master failed to start (check log above for details: "
                     "MasterServiceImpl init, AddService, or port in use)"
                  << std::endl;
        return 1;
    }
    std::cout << "[DCP] master started. listen=0.0.0.0:" << FLAGS_port << std::endl;

    // 步骤 5：阻塞等待退出信号（SIGINT/SIGTERM）
    app.RunUntilAskedToQuit();
    std::cout << "[DCP] master stopped." << std::endl;
    return 0;
}

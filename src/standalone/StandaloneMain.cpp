/**
 * @file StandaloneMain.cpp
 * @brief 单机模式进程入口
 *
 * 单机模式进程的主入口点，负责解析命令行参数并启动服务。
 *
 * @section standalone_main_usage 使用方式
 *
 * @code
 * # 使用默认配置启动
 * dcp_standalone
 *
 * # 指定端口启动
 * dcp_standalone --port=9000
 *
 * # 使用配置文件启动
 * dcp_standalone --flagfile=config/standalone.conf
 * @endcode
 *
 * @section standalone_main_flags GFlags 参数
 *
 * --port：服务端口，默认 8710
 * --output_dir：结果输出目录，默认 ./outputs
 * --logging_level：日志级别，默认 INFO
 * --logging_dir：日志目录，默认 ./logs
 */

#include <iostream>

#include <gflags/gflags.h>

#include "StandaloneApp.h"

/// 服务端口，默认 8710
DEFINE_int32(port, 8710, "Standalone server port");

/// 结果输出目录，默认 "./outputs"
DEFINE_string(output_dir, "./outputs", "Output directory");

/// 日志级别，可选值：INFO, WARNING, ERROR, FATAL
DEFINE_string(logging_level, "INFO", "Log level: INFO, WARNING, ERROR, FATAL");

/// 日志输出目录
DEFINE_string(logging_dir, "./logs", "Log directory");

/**
 * @brief 主函数
 *
 * 执行流程：
 * 1. 加载默认配置文件
 * 2. 解析命令行参数
 * 3. 创建 StandaloneApp 实例
 * 4. 启动服务
 * 5. 阻塞等待退出信号
 * 6. 停止服务
 */
int main(int argc, char* argv[]) {
    // 步骤 1：尝试加载默认配置文件
    google::SetCommandLineOption("flagfile", "config/standalone.conf");

    // 步骤 2：解析命令行参数（覆盖配置文件）
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    // 步骤 3：创建配置
    dcp::StandaloneApp::Options options;
    options.port = FLAGS_port;
    options.outputDir = FLAGS_output_dir;
    options.loggingLevel = FLAGS_logging_level;
    options.loggingDir = FLAGS_logging_dir;

    // 步骤 4：创建并启动应用
    dcp::StandaloneApp app(options);
    if (!app.Start()) {
        std::cerr << "[DCP] Standalone failed to start" << std::endl;
        return 1;
    }

    // 步骤 5：阻塞等待退出信号（SIGINT/SIGTERM）
    app.RunUntilAskedToQuit();

    // 步骤 6：停止服务（析构时也会调用，此处显式调用以打印日志）
    app.Stop();
    std::cout << "[DCP] Standalone exited" << std::endl;
    return 0;
}

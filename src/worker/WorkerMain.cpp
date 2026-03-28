/**
 * @file WorkerMain.cpp
 * @brief Worker 进程入口文件
 *
 * Worker 进程的主入口点，负责解析命令行参数并启动 Worker 服务。
 *
 * @section worker_main_config 配置优先级
 *
 * 配置加载优先级（从高到低）：
 * 1. 命令行 GFlags 参数
 * 2. flagfile 配置文件 (config/worker.conf)
 * 3. 代码默认值
 *
 * @section worker_main_usage 使用方式
 *
 * @code
 * # 使用默认配置启动
 * dcp_worker
 *
 * # 指定 Master 地址启动
 * dcp_worker --master_endpoint=192.168.1.100:8710
 *
 * # 使用配置文件启动
 * dcp_worker --flagfile=config/worker.conf
 * @endcode
 *
 * @section worker_main_flags GFlags 参数
 *
 * --master_endpoint：Master 地址，默认 127.0.0.1:8710
 * --worker_endpoint：Worker 监听地址，默认 127.0.0.1:8720
 * --output_dir：结果输出目录，默认 ./outputs
 * --logging_level：日志级别，默认 INFO
 * --logging_dir：日志目录，默认 ./logs
 *
 * @see dcp::WorkerApp
 */

#include <iostream>

#include <gflags/gflags.h>

#include "WorkerApp.h"

/// Master 地址，格式 "ip:port"，默认 "127.0.0.1:8710"
DEFINE_string(master_endpoint, "127.0.0.1:8710", "Master address");

/// Worker 监听地址，格式 "ip:port"，默认 "127.0.0.1:8720"
DEFINE_string(worker_endpoint, "127.0.0.1:8720", "Worker listen endpoint");

/// 结果输出目录，默认 "./outputs"
DEFINE_string(output_dir, "./outputs", "Output directory");

/// 日志级别，可选值：INFO, WARNING, ERROR, FATAL
DEFINE_string(logging_level, "INFO", "Log level: INFO, WARNING, ERROR, FATAL");

/// 日志输出目录
DEFINE_string(logging_dir, "./logs", "Log directory");

/// 算法插件包根目录，每个子目录包含 plugin.yaml 和插件可执行文件
DEFINE_string(plugin_dir, "./plugins", "Plugin package root directory");

/**
 * @brief 主函数
 *
 * 执行流程：
 * 1. 加载默认配置文件
 * 2. 解析命令行参数
 * 3. 创建 WorkerApp 实例
 * 4. 启动 Worker 服务
 * 5. 阻塞等待退出信号
 * 6. 停止 Worker 服务
 *
 * @param argc 参数个数
 * @param argv 参数数组
 * @return 0 表示正常退出，1 表示启动失败
 */
int main(int argc, char* argv[]) {
    // 步骤 1：尝试加载默认配置文件
    google::SetCommandLineOption("flagfile", "config/worker.conf");

    // 步骤 2：解析命令行参数（覆盖配置文件）
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    // 步骤 3：创建 WorkerApp 配置
    dcp::WorkerApp::Options options;
    options.masterAddress = FLAGS_master_endpoint;
    options.workerEndpoint = FLAGS_worker_endpoint;
    options.workerVersion = "v1";
    options.outputDir = FLAGS_output_dir;
    options.pluginDir = FLAGS_plugin_dir;
    options.loggingLevel = FLAGS_logging_level;
    options.loggingDir = FLAGS_logging_dir;

    // 步骤 4：创建并启动 WorkerApp
    dcp::WorkerApp app(options);
    if (!app.Start()) {
        std::cerr << "[DCP] worker start failed. master=" << options.masterAddress
                  << ", endpoint=" << options.workerEndpoint << std::endl;
        return 1;
    }
    std::cout << "[DCP] worker started. master=" << options.masterAddress
              << ", endpoint=" << options.workerEndpoint << std::endl;

    // 步骤 5：阻塞等待退出信号（SIGINT/SIGTERM）
    app.RunUntilAskedToQuit();

    // 步骤 6：停止 Worker 服务
    app.Stop();
    std::cout << "[DCP] worker stopped." << std::endl;
    return 0;
}

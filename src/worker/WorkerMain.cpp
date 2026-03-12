/**
 * @file WorkerMain.cpp
 * @brief Worker 进程入口文件
 *
 * 配置优先级（从高到低）：
 * 1. 命令行 GFlags
 * 2. flagfile (config/worker.conf)
 * 3. 代码默认值
 *
 * 使用方式：
 * @code
 * dcp_worker
 * dcp_worker --flagfile=config/worker.conf --master=127.0.0.1:8710
 * @endcode
 *
 * @see dcp::WorkerApp
 */

#include <iostream>

#include <gflags/gflags.h>

#include "WorkerApp.h"

DEFINE_string(master_endpoint, "127.0.0.1:8710", "Master address");
DEFINE_string(worker_endpoint, "127.0.0.1:8720", "Worker listen endpoint");
DEFINE_int32(max_concurrency, 4, "Max concurrent tasks");
DEFINE_string(output_dir, "./outputs", "Output directory");

DEFINE_string(logging_level, "INFO", "Log level: INFO, WARNING, ERROR, FATAL");
DEFINE_string(logging_dir, "./logs", "Log directory");

int main(int argc, char* argv[]) {
    google::SetCommandLineOption("flagfile", "config/worker.conf");
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    dcp::WorkerApp::Options options;
    options.masterAddress = FLAGS_master_endpoint;
    options.workerEndpoint = FLAGS_worker_endpoint;
    options.workerVersion = "v1";
    options.maxConcurrency = static_cast<uint32_t>(FLAGS_max_concurrency > 0 ? FLAGS_max_concurrency : 4);
    options.outputDir = FLAGS_output_dir;
    options.loggingLevel = FLAGS_logging_level;
    options.loggingDir = FLAGS_logging_dir;

    dcp::WorkerApp app(options);
    const std::string status = app.Start();
    std::cout << "[DCP] worker started. status=" << status
              << ", master=" << options.masterAddress
              << ", endpoint=" << options.workerEndpoint << std::endl;
    if (status != "OK") {
        return 1;
    }

    app.RunUntilAskedToQuit();
    app.Stop();
    std::cout << "[DCP] worker stopped." << std::endl;
    return 0;
}

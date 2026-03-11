/**
 * @file WorkerMain.cpp
 * @brief Worker 进程入口文件
 *
 * 配置优先级（从高到低）：
 * 1. 命令行 GFlags
 * 2. YAML 配置文件
 * 3. 代码默认值
 *
 * 使用方式：
 * @code
 * dcp_worker --config=./config/worker.yaml --manager=127.0.0.1:8710
 * @endcode
 *
 * @see dcp::WorkerApp
 */

#include <iostream>

#include <gflags/gflags.h>

#include "WorkerApp.h"
#include "config/ConfigLoader.h"

DEFINE_string(config, "./config/worker.yaml", "YAML config file path");
DEFINE_string(manager, "", "Manager address (overrides config)");
DEFINE_string(endpoint, "", "Worker endpoint (overrides config)");
DEFINE_int32(max_concurrency, 0, "Max concurrent tasks (0=use config value)");

int main(int argc, char* argv[]) {
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    dcp::WorkerConfig config;
    try {
        config = dcp::ConfigLoader::LoadWorkerConfig(FLAGS_config);
    } catch (const std::exception& e) {
        std::cerr << "[WARN] Failed to load config from " << FLAGS_config
                  << ", using defaults. Error: " << e.what() << std::endl;
    }

    if (!FLAGS_manager.empty()) {
        config.manager.address = FLAGS_manager;
    }
    if (!FLAGS_endpoint.empty()) {
        config.worker.endpoint = FLAGS_endpoint;
    }

    dcp::WorkerApp::Options options;
    options.managerAddress = config.manager.address;
    options.workerEndpoint = config.worker.endpoint;
    options.workerVersion = "v1";
    options.maxConcurrency = (FLAGS_max_concurrency > 0)
        ? static_cast<uint32_t>(FLAGS_max_concurrency)
        : config.governance.max_concurrency;
    options.outputDir = "./outputs";

    dcp::WorkerApp app(options);
    const std::string status = app.Start();
    std::cout << "[DCP] worker started. status=" << status
              << ", manager=" << options.managerAddress
              << ", endpoint=" << options.workerEndpoint << std::endl;
    if (status != "OK") {
        return 1;
    }

    app.RunUntilAskedToQuit();
    app.Stop();
    std::cout << "[DCP] worker stopped." << std::endl;
    return 0;
}

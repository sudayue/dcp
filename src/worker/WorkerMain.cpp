/**
 * @file WorkerMain.cpp
 * @brief Worker 进程入口文件
 *
 * 本文件是 DCP Worker 进程的主入口点，负责启动 Worker 应用并运行直到收到退出信号。
 * 入口层保持轻量，业务逻辑统一下沉到 WorkerApp。
 *
 * 配置优先级（从高到低）：
 * 1. 命令行参数
 * 2. YAML 配置文件
 * 3. 默认值
 *
 * 使用方式：
 * @code
 * # 配置文件方式
 * dcp_worker --config=./config/worker.yaml
 *
 * # 命令行方式（覆盖配置文件）
 * dcp_worker --config=./config/worker.yaml --manager=127.0.0.1:8710
 * @endcode
 *
 * @see dcp::WorkerApp
 */

#include <iostream>
#include <cstring>

#include "WorkerApp.h"
#include "config/ConfigLoader.h"

namespace {

/**
 * @brief 解析配置文件路径
 * @param argc 参数个数
 * @param argv 参数数组
 * @return 配置文件路径（空表示使用默认）
 */
std::string GetConfigPath(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (strncmp(argv[i], "--config=", 9) == 0) {
            return argv[i] + 9;
        }
    }
    return "";
}

/**
 * @brief 解析命令行参数获取 Manager 地址
 * @param argc 参数个数
 * @param argv 参数数组
 * @return Manager 地址（如 "127.0.0.1:8710"）
 */
std::string GetManagerAddress(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (strncmp(argv[i], "--manager=", 10) == 0) {
            return argv[i] + 10;
        }
    }
    return "";
}

/**
 * @brief 解析命令行参数获取 Worker endpoint
 * @param argc 参数个数
 * @param argv 参数数组
 * @return Worker endpoint（如 "127.0.0.1:8720"）
 */
std::string GetWorkerEndpoint(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (strncmp(argv[i], "--endpoint=", 11) == 0) {
            return argv[i] + 11;
        }
    }
    return "";
}

}  // namespace

/**
 * @brief Worker 进程主函数
 * @param argc 参数个数
 * @param argv 参数数组
 * @return 0 表示正常退出，1 表示启动失败
 *
 * 执行流程：
 * 1. 解析配置文件路径
 * 2. 加载 YAML 配置
 * 3. 命令行参数覆盖
 * 4. 创建 WorkerApp 实例
 * 5. 启动服务
 * 6. 阻塞等待退出信号
 * 7. 清理资源并退出
 */
int main(int argc, char* argv[]) {
    // 1. 解析配置文件路径
    std::string configPath = GetConfigPath(argc, argv);
    if (configPath.empty()) {
        configPath = "./config/worker.yaml";
    }

    // 2. 加载 YAML 配置（如果加载失败，使用默认配置）
    dcp::WorkerConfig config;
    try {
        config = dcp::ConfigLoader::LoadWorkerConfig(configPath);
    } catch (const std::exception& e) {
        std::cerr << "[WARN] Failed to load config from " << configPath
                  << ", using default config. Error: " << e.what() << std::endl;
    }

    // 3. 命令行参数覆盖
    std::string managerAddress = GetManagerAddress(argc, argv);
    if (!managerAddress.empty()) {
        config.manager.address = managerAddress;
    }

    std::string workerEndpoint = GetWorkerEndpoint(argc, argv);
    if (!workerEndpoint.empty()) {
        config.worker.endpoint = workerEndpoint;
    }

    // 4. 构建 WorkerApp::Options
    dcp::WorkerApp::Options options;
    options.managerAddress = config.manager.address;
    options.workerEndpoint = config.worker.endpoint;
    options.workerVersion = config.worker.version;
    options.maxConcurrency = static_cast<uint32_t>(config.execution.max_concurrency);
    options.idleSleepMs = static_cast<uint32_t>(config.execution.idle_sleep_ms);
    options.outputDir = config.bellhop.output_dir;

    // 5. 创建并启动 WorkerApp
    dcp::WorkerApp app(options);
    const std::string status = app.Start();
    std::cout << "[DCP] worker started. status=" << status
              << ", manager=" << options.managerAddress
              << ", endpoint=" << options.workerEndpoint << std::endl;
    if (status != "OK") {
        return 1;
    }

    // 6. 阻塞等待退出信号
    app.RunUntilAskedToQuit();

    // 7. 清理资源
    app.Stop();
    std::cout << "[DCP] worker stopped." << std::endl;
    return 0;
}

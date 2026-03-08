/**
 * @file ManagerMain.cpp
 * @brief Manager 进程入口
 * 
 * 负责解析配置文件和命令行参数，启动 Manager 应用。
 * 入口层保持轻量：只做状态打印与退出码约定，不承载业务逻辑。
 * 
 * 配置优先级（从高到低）：
 * 1. 命令行参数
 * 2. YAML 配置文件
 * 3. 默认值
 * 
 * 使用方式：
 * @code
 * # 配置文件方式
 * dcp_manager --config=/path/to/manager.yaml
 * 
 * # 命令行方式
 * dcp_manager --config=/path/to/manager.yaml --listen=0.0.0.0:8710
 * @endcode
 */

#include <iostream>
#include <cstring>

#include "ManagerApp.h"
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
 * @brief 解析命令行参数获取监听地址
 * @param argc 参数个数
 * @param argv 参数数组
 * @return 监听地址（如 "0.0.0.0:8710"）
 * 
 * 优先级：命令行参数 > 默认值
 */
std::string GetListenAddress(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (strncmp(argv[i], "--listen=", 9) == 0) {
            return argv[i] + 9;
        }
    }
    return "";
}

}  // namespace

/**
 * @brief Manager 进程主入口
 * @param argc 参数个数
 * @param argv 参数数组
 * @return 0 表示正常退出，1 表示启动失败
 * 
 * 启动流程：
 * 1. 解析配置文件路径
 * 2. 加载 YAML 配置
 * 3. 命令行参数覆盖
 * 4. 创建 ManagerApp 实例
 * 5. 启动服务
 */
int main(int argc, char* argv[]) {
    // 1. 解析配置文件路径
    std::string configPath = GetConfigPath(argc, argv);
    if (configPath.empty()) {
        configPath = "./config/manager.yaml";
    }
    
    // 2. 加载 YAML 配置（如果加载失败，使用默认配置）
    dcp::ManagerConfig config;
    try {
        config = dcp::ConfigLoader::LoadManagerConfig(configPath);
    } catch (const std::exception& e) {
        std::cerr << "[WARN] Failed to load config from " << configPath 
                  << ", using default config. Error: " << e.what() << std::endl;
    }
    
    // 3. 命令行参数覆盖
    std::string listenAddress = GetListenAddress(argc, argv);
    if (!listenAddress.empty()) {
        config.manager.listen = listenAddress;
    }
    
    // 4. 构建 ManagerApp::Options
    dcp::ManagerApp::Options options;
    options.listenAddress = config.manager.listen;
    options.storeType = config.store.type;
    options.dbPath = config.store.db_path;
    
    dcp::ManagerApp app(options);
    const std::string status = app.Start();
    std::cout << "[DCP] manager started. status=" << status
              << ", listen=" << app.ListenAddress()
              << ", store_type=" << options.storeType << std::endl;
    if (status != "OK") {
        return 1;
    }
    
    // 5. 阻塞等待退出信号
    app.RunUntilAskedToQuit();
    std::cout << "[DCP] manager stopped." << std::endl;
    return 0;
}

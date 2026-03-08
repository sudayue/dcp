/**
 * @file ConfigLoader.h
 * @brief 配置文件加载器头文件
 *
 * 支持从YAML文件加载配置，并允许环境变量覆盖
 */

#ifndef DCP_COMMON_CONFIG_CONFIG_LOADER_H
#define DCP_COMMON_CONFIG_CONFIG_LOADER_H

#include <memory>
#include <string>
#include <vector>

#include <yaml-cpp/yaml.h>

namespace dcp {

// ==================== 公共配置 ====================

/**
 * @brief 日志配置（Manager 和 Worker 共用）
 */
struct LoggingConfig {
    std::string level = "INFO";
    std::string dir = "./logs";
    int bufsecs = 30;
    int max_log_size = 100;
};

// ==================== Manager配置 ====================

struct ManagerConfig {
    // Manager服务配置
    struct ManagerServiceConfig {
        std::string listen = "0.0.0.0:8710";
    } manager;

    // 存储配置
    struct StoreConfig {
        std::string type = "memory";
        std::string db_path = "/var/lib/dcp/dcp.db";
    } store;

    // 心跳配置
    struct HeartbeatConfig {
        int interval_sec = 5;
        int timeout_ms = 15000;
    } heartbeat;

    // 租约配置
    struct LeaseConfig {
        int timeout_ms = 60000;
    } lease;

    // 重试配置
    struct RetryConfig {
        int max_retry = 5;
        std::vector<int> intervals_ms = {1000, 5000, 30000, 60000, 120000};
    } retry;

    // Worker 注册表配置
    struct WorkerRegistryConfig {
        std::string file = "./config/workers.list";
        std::string load_balancer = "rr";
    } worker_registry;

    // 日志配置
    LoggingConfig logging;
};

// ==================== Worker配置 ====================

struct WorkerConfig {
    // Worker服务配置
    struct WorkerServiceConfig {
        std::string endpoint = "127.0.0.1:8720";
        std::string version = "v1";
    } worker;

    // Manager地址配置
    struct ManagerAddressConfig {
        std::string address = "127.0.0.1:8710";
    } manager;

    // 执行配置
    struct ExecutionConfig {
        int max_concurrency = 4;
        int idle_sleep_ms = 500;
        int stop_timeout_ms = 5000;
    } execution;

    // Bellhop执行配置
    struct BellhopConfig {
        std::string output_dir = "./outputs";
        int num_threads = 1;
    } bellhop;

    // 日志配置
    LoggingConfig logging;
};

// ==================== ConfigLoader类 ====================

class ConfigLoader {
public:
    /**
     * @brief 加载Manager配置
     * @param configPath 配置文件路径
     * @return ManagerConfig 配置对象
     */
    static ManagerConfig LoadManagerConfig(const std::string& configPath);

    /**
     * @brief 加载Worker配置
     * @param configPath 配置文件路径
     * @return WorkerConfig 配置对象
     */
    static WorkerConfig LoadWorkerConfig(const std::string& configPath);

private:
    /**
     * @brief 检查文件是否存在
     * @param path 文件路径
     * @return 是否存在
     */
    static bool FileExists(const std::string& path);

    /**
     * @brief 模板辅助函数：加载可选字段
     */
    template<typename T>
    static void LoadField(const YAML::Node& parent, const std::string& key, T& out) {
        if (parent[key]) {
            out = parent[key].as<T>();
        }
    }

    /**
     * @brief 加载日志配置
     */
    static void LoadLoggingConfig(const YAML::Node& yaml, LoggingConfig& config);
};

}  // namespace dcp

#endif  // DCP_COMMON_CONFIG_CONFIG_LOADER_H

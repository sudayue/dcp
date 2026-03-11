/**
 * @file ConfigLoader.h
 * @brief 配置文件加载器头文件
 *
 * 支持从YAML文件加载配置，仅保留必要参数支持配置文件设置。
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
};

// ==================== Manager配置 ====================

/**
 * @brief Manager 治理配置
 */
struct ManagerGovernanceConfig {
    int connect_timeout_ms = 3000;      // RPC 连接超时
    int task_timeout_ms = 120000;       // 任务执行超时
    int max_retry = 3;                  // RPC 最大重试次数
    int backup_request_ms = 60000;      // 备份请求延迟
    int max_concurrency = 10;           // 最大并发任务数
    int heartbeat_timeout_sec = 15;     // 心跳超时
    int lease_timeout_sec = 60;         // 租约超时
    int retry_interval_sec = 30;        // 业务重试间隔
};

struct ManagerConfig {
    // Manager服务配置
    int port = 8710;

    // 治理配置
    ManagerGovernanceConfig governance;

    // 日志配置
    LoggingConfig logging;
};

// ==================== Worker配置 ====================

/**
 * @brief Worker 治理配置
 */
struct WorkerGovernanceConfig {
    int heartbeat_interval_sec = 5;     // 心跳间隔
    int connect_timeout_ms = 3000;      // RPC 连接超时
    int task_timeout_ms = 120000;       // 任务执行超时
    int max_concurrency = 4;            // 最大并发任务数
};

struct WorkerConfig {
    // Worker服务配置
    struct WorkerServiceConfig {
        std::string endpoint = "127.0.0.1:8720";
    } worker;

    // Manager地址配置
    struct ManagerAddressConfig {
        std::string address = "127.0.0.1:8710";
    } manager;

    // 治理配置
    WorkerGovernanceConfig governance;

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

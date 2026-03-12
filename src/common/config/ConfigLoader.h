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
 * @brief 日志配置（Master 和 Worker 共用）
 */
struct LoggingConfig {
    std::string level = "INFO";
    std::string dir = "./logs";
};

// ==================== Master配置 ====================

/**
 * @brief Master 治理配置
 */
struct MasterGovernanceConfig {
    int connect_timeout_ms = 3000;      // RPC 连接超时
    int task_timeout_ms = 120000;       // 任务执行超时
    int max_retry = 3;                  // RPC 最大重试次数
    int backup_request_ms = 60000;      // 备份请求延迟
    int max_concurrency = 10;           // 最大并发任务数
    int heartbeat_timeout_sec = 15;     // 心跳超时
    int lease_timeout_sec = 60;         // 租约超时
    int retry_interval_sec = 30;        // 业务重试间隔
};

struct MasterConfig {
    // Master服务配置
    int port = 8710;

    // 治理配置
    MasterGovernanceConfig governance;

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

    // Master地址配置
    struct MasterAddressConfig {
        std::string address = "127.0.0.1:8710";
    } master;

    // 治理配置
    WorkerGovernanceConfig governance;

    // 日志配置
    LoggingConfig logging;
};

// ==================== ConfigLoader类 ====================

class ConfigLoader {
public:
    /**
     * @brief 加载Master配置
     * @param configPath 配置文件路径
     * @return MasterConfig 配置对象
     */
    static MasterConfig LoadMasterConfig(const std::string& configPath);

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

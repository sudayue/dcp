/**
 * @file config/AppConfig.h
 * @brief 统一应用配置结构体
 *
 * 为 Master / Worker / Standalone 三种进程模式提供类型安全的配置结构体，
 * 支持从 YAML 文件反序列化。
 *
 * @section config_priority 配置优先级
 *
 * YAML 配置文件 > 结构体默认值
 */

#ifndef DCP_COMMON_CONFIG_APP_CONFIG_H
#define DCP_COMMON_CONFIG_APP_CONFIG_H

#include <cstdint>
#include <string>
#include <string_view>

namespace dcp {

/**
 * @brief Channel（RPC 连接池）相关配置
 */
struct ChannelConfig {
    int connectTimeoutMs = 3000;
    int timeoutMs = 120000;
    int maxRetry = 3;
};

/**
 * @brief Master 进程配置
 */
struct MasterConfig {
    int port = 8710;
    ChannelConfig channel;
    int calculateTimeoutMs = 120000;
    int maxCompletedJobs = 100;
    int64_t jobTtlMs = 10 * 60 * 1000;  ///< 已完成作业 TTL（默认 10 分钟，0=禁用）
};

/**
 * @brief Worker 进程配置
 */
struct WorkerConfig {
    std::string masterAddress = "127.0.0.1:8710";
    std::string endpoint = "127.0.0.1:8720";
    int maxConcurrency = 4;
};

/**
 * @brief Standalone 进程配置
 */
struct StandaloneConfig {
    int port = 8710;
    int maxCompletedJobs = 100;           ///< 已完成作业最大缓存数（0=不限）
};

/**
 * @brief 日志配置
 */
struct LoggingConfig {
    std::string level = "INFO";
    std::string dir = "./logs";
};

/**
 * @brief 统一应用配置
 *
 * 包含所有进程模式的配置段，加载时按需取用对应字段。
 */
struct AppConfig {
    MasterConfig master;
    WorkerConfig worker;
    StandaloneConfig standalone;
    LoggingConfig logging;

    /**
     * @brief 加载 YAML 配置文件
     * @param path YAML 文件路径
     * @return true 成功，false 失败
     */
    bool LoadFromFile(const std::string& path);
};

/**
 * @brief 从命令行参数中解析 --config=<path> 的值
 *
 * 用于替代 gflags 的 --config 标志解析。仅处理 --config=value 格式。
 *
 * @param argc 参数个数
 * @param argv 参数数组
 * @param defaultPath 未指定时的默认路径
 * @return YAML 配置文件路径
 */
inline std::string ParseConfigPath(int argc, char* argv[],
                                   const std::string& defaultPath = "config/dcp.yaml") {
    constexpr std::string_view kConfigPrefix = "--config=";
    for (int i = 1; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg.size() >= kConfigPrefix.size() &&
            arg.compare(0, kConfigPrefix.size(), kConfigPrefix) == 0)
            return std::string(arg.substr(kConfigPrefix.size()));
    }
    return defaultPath;
}

}  // namespace dcp

#endif  // DCP_COMMON_CONFIG_APP_CONFIG_H

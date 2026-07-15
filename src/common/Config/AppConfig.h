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
#include <cstring>
#include <string>
#include <vector>

#include "Log/LogConfig.h"

namespace dcp {

// ===== 全局默认配置常量（唯一定义点） =====

/** Master/Worker/Plugin 间通用 RPC 协议 */
constexpr const char* kBrpcProtocol = "baidu_std";

constexpr int kDefaultMasterPort = 8710;
constexpr int kDefaultWorkerPort = 8720;
constexpr int kDefaultConnectTimeoutMs = 3000;
constexpr int kDefaultChannelTimeoutMs = 120000;
constexpr int kDefaultCalculateTimeoutMs = 120000;
constexpr int kDefaultChannelMaxRetry = 3;
constexpr int kDefaultMaxCompletedJobs = 100;
constexpr int64_t kDefaultJobTtlMs = 10 * 60 * 1000;  ///< 10 分钟
constexpr int kDefaultMaxConcurrency = 4;
constexpr const char* kDefaultMasterAddress = "127.0.0.1:8710";
constexpr const char* kDefaultWorkerEndpoint = "127.0.0.1:8720";
constexpr const char* kDefaultPluginDatabasePath = "data/plugins.db";

/**
 * @brief brpc RESTful 路由映射（Master/Standalone 共用）
 *
 * 注意：brpc 的 RESTful mapping 不支持声明 HTTP Method，所有映射 URL 对所有 Method 开放；
 * 读写语义由客户端约定。如需 Method 白名单请在反向代理层配置。
 */
constexpr const char* kRestfulMapping =
    "/api/dcp/v1/jobs/calculate => Calculate, "
    "/api/dcp/v1/jobs/submit => SubmitJob, "
    "/api/dcp/v1/jobs/status => QueryJob, "
    "/api/dcp/v1/algorithms => ListAlgorithms, "
    "/api/dcp/v1/models => ListModels";

/**
 * @brief Channel（RPC 连接池）相关配置
 */
struct ChannelConfig
{
    int connectTimeoutMs = kDefaultConnectTimeoutMs;
    int timeoutMs = kDefaultChannelTimeoutMs;
    int maxRetry = kDefaultChannelMaxRetry;
};

/**
 * @brief Master 进程配置
 */
struct MasterConfig
{
    int port = kDefaultMasterPort;
    ChannelConfig channel;
    int calculateTimeoutMs = kDefaultCalculateTimeoutMs;
    int maxCompletedJobs = kDefaultMaxCompletedJobs;
    int64_t jobTtlMs = kDefaultJobTtlMs;
};

/**
 * @brief Worker 进程配置
 */
struct WorkerConfig
{
    std::string masterAddress = kDefaultMasterAddress;
    std::string endpoint = kDefaultWorkerEndpoint;
    int maxConcurrency = kDefaultMaxConcurrency;
    std::string pluginDatabasePath = kDefaultPluginDatabasePath;
    std::vector<std::string> allowedPluginEndpointHosts;
};

/**
 * @brief Standalone 进程配置
 */
struct StandaloneConfig
{
    int port = kDefaultMasterPort;
    int maxCompletedJobs = kDefaultMaxCompletedJobs;
    std::string pluginDatabasePath = kDefaultPluginDatabasePath;
    std::vector<std::string> allowedPluginEndpointHosts;
};

/** @brief 插件注册平面安全配置 */
struct PluginSecurityConfig
{
    std::string registrationSecret;
};

/**
 * @brief 统一应用配置
 *
 * 包含所有进程模式的配置段，加载时按需取用对应字段。
 */
struct AppConfig
{
    MasterConfig master;
    WorkerConfig worker;
    StandaloneConfig standalone;
    PluginSecurityConfig pluginSecurity;
    log::LogConfig logging;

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
inline std::string ParseConfigPath(int argc, char* argv[], const std::string& defaultPath = "config/dcp.yaml")
{
    // C++11: 使用 const char* + sizeof 替代 std::string_view
    static const char kConfigPrefix[] = "--config=";
    static const size_t kPrefixLen = sizeof(kConfigPrefix) - 1;  // 编译期常量，-1 去掉 '\0'
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        size_t argLen = strlen(arg);
        if (argLen >= kPrefixLen && strncmp(arg, kConfigPrefix, kPrefixLen) == 0)
            return std::string(arg + kPrefixLen);
    }
    return defaultPath;
}

}  // namespace dcp

#endif  // DCP_COMMON_CONFIG_APP_CONFIG_H

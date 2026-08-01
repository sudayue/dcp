/**
 * @file StandaloneApp.h
 * @brief 单机模式应用（统一架构）
 *
 * 复用 Master 的 WorkerRouter/JobManager 与 TaskExecutor，实现本地执行与查询。
 *
 * @section standalone_unified 统一架构
 *
 * StandaloneApp 本质上是 Master + Worker 同进程组合：
 * - 复用 WorkerRouter 与 JobManager 的同步、异步路由语义
 * - 通过进程内回调将路由请求交给 TaskExecutor
 * - 插件通过 RegisterPlugin RPC 自注册到 PluginService
 *
 * StandaloneApp 唯一持有各组件，并保证进程内 Adapter 和事件回调存续期间 PluginService 与 TaskExecutor 有效。
 *
 * @see JobManager
 * @see PluginService
 * @see TaskExecutor
 */

#ifndef DCP_STANDALONE_STANDALONE_APP_H
#define DCP_STANDALONE_STANDALONE_APP_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <brpc/server.h>

#include "Log/LogConfig.h"
#include "master_http.pb.h"
#include "plugins/PluginConstants.h"

namespace dcp {

inline constexpr int kDefaultStandalonePort = 8710;
inline constexpr const char* kDefaultStandalonePluginRuntimeDatabasePath = "data/plugin_runtime.db";
inline constexpr std::chrono::milliseconds kStandaloneWorkerSnapshotTtl = std::chrono::milliseconds::max();

class HttpGateway;
class JobManager;
class JobRegistry;
class PluginDirectory;
class PluginClient;
class PluginService;
class PluginRegistrationRpc;
class StandaloneWorkerExecution;
class TaskExecutor;
class WorkerDirectory;
class WorkerRouter;
class WorkerSessionInvalidator;

/**
 * @class StandaloneApp
 * @brief 单机模式应用管理器
 *
 * 管理单机模式进程的完整生命周期。
 * 内部组合 WorkerRouter、JobManager 与 TaskExecutor 实现本地执行。
 */
class StandaloneApp
{
public:
    /**
     * @struct Options
     * @brief 单机应用配置选项
     */
    struct Options
    {
        int port;                                                                  ///< HTTP 服务端口
        std::string pluginRuntimeDatabasePath;                                     ///< 插件运行诊断数据库路径
        std::vector<std::string> allowedPluginEndpointHosts;                       ///< 允许反连的插件主机或 DNS 后缀
        std::int64_t pluginLeaseTtlMs = kDefaultPluginLeaseTtlMs;                  ///< 插件租约 TTL（ms），生产 30s
        std::int64_t healthProbeIntervalMs = kDefaultWorkerHealthProbeIntervalMs;  ///< 健康探测周期（ms），生产 30s

        Options() : port(kDefaultStandalonePort), pluginRuntimeDatabasePath(kDefaultStandalonePluginRuntimeDatabasePath)
        {
        }
    };

    /**
     * @brief 构造函数
     *
     * 构造阶段仅做配置初始化，不启动服务。
     *
     * @param options 配置选项
     */
    explicit StandaloneApp(const Options& options = Options());

    /**
     * @brief 析构函数
     *
     * 自动调用 Stop() 确保服务已停止。
     */
    ~StandaloneApp();

    // 禁止拷贝
    StandaloneApp(const StandaloneApp&) = delete;
    StandaloneApp& operator=(const StandaloneApp&) = delete;

    /**
     * @brief 启动服务
     *
     * 执行流程：
     * 1. 幂等检查：避免重复启动
     * 2. 创建 WorkerRouter、JobManager 并连接本地 TaskExecutor
     * 3. 启动 HTTP/RPC Server
     *
     * @return true 启动成功，false 启动失败
     */
    bool Start();

    /**
     * @brief 主循环
     *
     * 阻塞运行直到收到退出信号（SIGINT/SIGTERM）。
     *
     * @note 必须先调用 Start() 成功后才可调用此方法
     */
    void RunUntilAskedToQuit();

    /**
     * @brief 停止服务
     *
     * 优雅停止 HTTP/RPC Server 并释放资源。
     *
     * @note 可重复调用（幂等操作）
     */
    void Stop();

    /**
     * @brief 查询作业状态
     */
    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response);

    /**
     * @brief 获取内部服务实例（供 StandaloneApp 的子组件或内省使用）
     */
private:
    Options m_options;
    std::atomic<bool> m_started{false};
    std::unique_ptr<WorkerDirectory> m_workerDirectory;
    std::unique_ptr<JobRegistry> m_jobRegistry;
    std::unique_ptr<WorkerSessionInvalidator> m_sessionInvalidator;
    std::unique_ptr<PluginDirectory> m_pluginDirectory;
    std::unique_ptr<PluginClient> m_pluginClient;
    std::unique_ptr<PluginService> m_pluginService;
    std::unique_ptr<PluginRegistrationRpc> m_registrationRpc;
    std::unique_ptr<TaskExecutor> m_taskExecutor;
    std::unique_ptr<StandaloneWorkerExecution> m_workerExecution;
    std::unique_ptr<WorkerRouter> m_workerRouter;
    std::unique_ptr<JobManager> m_jobManager;
    std::unique_ptr<HttpGateway> m_httpGateway;
    std::unique_ptr<brpc::Server> m_server;
    std::uint64_t m_localSnapshotRevision = 0;

    /// 创建本地 Master 路由核心与 TaskExecutor
    bool InitMasterAndWorker();
    /// 创建 brpc Server 并注册服务
    bool InitServer();
    /// 将本地 Worker 当前能力投影为 Master 可调度快照
    void RefreshLocalSnapshot();
    /// 输出启动日志信息
    void LogStartupInfo();
};

/**
 * @brief Standalone 进程级配置（应用选项 + 日志配置）
 *
 * 由 main() 经 LoadStandaloneProcessConfig 从 YAML 一次性构建，appOptions 传入 StandaloneApp，
 * logging 传入日志初始化。
 */
struct StandaloneProcessConfig
{
    StandaloneApp::Options appOptions;
    log::LogConfig logging;
};

/** @brief 从 YAML 构建类型化 Standalone 配置 */
StandaloneProcessConfig LoadStandaloneProcessConfig(const std::filesystem::path& path);

}  // namespace dcp

#endif  // DCP_STANDALONE_STANDALONE_APP_H

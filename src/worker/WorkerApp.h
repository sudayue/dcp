/**
 * @file WorkerApp.h
 * @brief Worker 进程应用层封装头文件
 *
 * 本文件定义了 WorkerApp 类，负责管理 Worker 生命周期，
 * 驱动注册、接收插件自注册、执行、上报循环。
 *
 * @section worker_app_design 设计原理
 *
 * WorkerApp 采用 RAII 模式管理资源：
 * - 构造时创建各组件实例（不触发网络请求）
 * - Start() 连接 Master、启动 RPC Server、注册 Worker
 * - RunUntilAskedToQuit() 阻塞等待退出信号
 * - Stop() 优雅停止各组件
 * - 析构时自动调用 Stop()
 *
 * @section worker_app_lifecycle 生命周期
 *
 * 1. 构造：初始化配置，创建 PluginService、TaskExecutor、MasterControlClient
 * 2. Start()：连接 Master、启动 RPC Server、注册 Worker
 * 3. RunUntilAskedToQuit()：阻塞运行直到退出信号
 * 4. Stop()：停止入口和生产者、join 上报组件、注销 Worker
 *
 * @see dcp::PluginService
 * @see dcp::MasterControlClient
 * @see dcp::TaskExecutor
 */

#ifndef DCP_WORKER_WORKER_APP_H
#define DCP_WORKER_WORKER_APP_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <bthread/bthread.h>

#include "Log/LogConfig.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginClient.h"
#include "Plugin/PluginService.h"
#include "Plugin/PluginRegistrationRpc.h"
#include "Control/JobEventDispatcher.h"
#include "Control/MasterControlClient.h"
#include "Control/SnapshotReporter.h"
#include "Control/SnapshotState.h"
#include "Task/TaskRpc.h"
#include "Task/TaskService.h"
#include "plugins/PluginConstants.h"

namespace dcp {

inline constexpr const char* kDefaultWorkerMasterControlAddress = "127.0.0.1:8711";
inline constexpr const char* kDefaultWorkerEndpoint = "127.0.0.1:8720";
inline constexpr int kDefaultWorkerMaxConcurrency = 4;
inline constexpr const char* kDefaultWorkerPluginRuntimeDatabasePath = "data/plugin_runtime.db";

/// Plugin 执行 RPC Channel 策略
struct PluginChannelPoolOptions
{
    int connectTimeoutMs = 3000;
    int rpcTimeoutMs = 120000;
    int maxRetry = 0;
};

/// Plugin 注册反向握手策略
struct PluginHandshakeOptions
{
    std::chrono::milliseconds timeout{3000};
};

/**
 * @class WorkerApp
 * @brief Worker 进程应用层封装
 *
 * 管理 Worker 生命周期，驱动注册、接收插件自注册、执行、上报循环。
 * 是 Worker 进程的顶层管理类。
 *
 * @section worker_app_config 配置优先级
 *
 * 配置参数优先级（从高到低）：
 * 1. 显式入参（Options 结构体，由 main() 从 YAML 加载）
 * 2. YAML 配置文件 (config/dcp.yaml)
 * 3. 结构体代码默认值
 */
class WorkerApp
{
public:
    enum class State
    {
        kCreated,
        kStarting,
        kRunning,
        kStopping,
        kStopped,
        kFailed,
    };

    enum class StartStage
    {
        kSnapshotReporter,
        kJobEventDispatcher,
        kHealthProbe,
        kTaskMonitor,
    };

    /**
     * @struct Options
     * @brief Worker 应用配置选项
     *
     * 封装所有可配置参数，支持通过代码或配置文件设置。
     */
    struct Options
    {
        std::string masterControlAddress;  ///\< Master 南向地址，格式 "ip:port"，默认 "127.0.0.1:8710"
        std::string workerEndpoint;        ///\< Worker 自身 endpoint（唯一标识），格式 "ip:port"，默认 "127.0.0.1:8720"
        int maxConcurrency = 4;            ///\< 最大并发作业数，默认 4
        std::string pluginRuntimeDatabasePath;                                     ///< 插件运行诊断数据库路径
        std::vector<std::string> allowedPluginEndpointHosts;                       ///< 允许反连的插件主机或 DNS 后缀
        std::int64_t pluginLeaseTtlMs = kDefaultPluginLeaseTtlMs;                  ///< 插件租约 TTL（ms），生产 30s
        std::int64_t healthProbeIntervalMs = kDefaultWorkerHealthProbeIntervalMs;  ///< 健康探测周期（ms），生产 30s
        int healthProbeRpcTimeoutMs = 1000;                                        ///< 单次健康探测 deadline（ms）
        std::size_t maxConcurrentHealthProbes = 4;                                 ///< 健康探测并发窗口
        MasterControlClientOptions masterControlClient;                            ///< Master 控制面 Channel 策略
        PluginChannelPoolOptions pluginChannel;                                    ///< Plugin 执行 RPC Channel 策略
        PluginHandshakeOptions pluginHandshake;                                    ///< Plugin 注册反向握手策略
        TaskServiceOptions taskService;                                            ///< Task 容量、轮询与保留策略
        SnapshotReporterOptions snapshotReporter;                                  ///< 快照心跳与退避策略
        JobEventDispatcherOptions jobEventDispatcher;                              ///< JobEvent 队列与停机刷新策略
        std::function<bool(StartStage)> failStartStage;                            ///< 测试启动故障注入

        /**
         * @brief 默认构造函数
         *
         * 使用生产默认值初始化所有可配置项。
         * Plugin 进程由部署系统独立启动并主动注册，Worker 不持有其安装路径。
         */
        Options()
            : masterControlAddress(kDefaultWorkerMasterControlAddress),
              workerEndpoint(kDefaultWorkerEndpoint),
              maxConcurrency(kDefaultWorkerMaxConcurrency),
              pluginRuntimeDatabasePath(kDefaultWorkerPluginRuntimeDatabasePath)
        {
        }
    };

    /**
     * @brief 构造函数（使用 Options）
     *
     * 构造阶段仅做配置解析，不触发网络请求。
     * 这样单测可按需控制 Start()/RunUntilAskedToQuit() 调用时机。
     *
     * @param options 配置选项
     */
    explicit WorkerApp(const Options& options);

    /**
     * @brief 析构函数
     *
     * 兜底调用 Stop()，确保异常退出时也能向 Master 注销 Worker。
     * Stop() 本身幂等，显式调用后析构函数再调为安全空操作。
     */
    ~WorkerApp();

    /**
     * @brief 启动 Worker 并完成注册
     *
     * 执行流程：
     * 1. 幂等检查：避免重复初始化
     * 2. 建立到 Master 的 RPC 连接
     * 3. 启动 RPC Server（端口 0 时由内核原子分配），读回真实监听地址
     * 4. 用真实监听地址向 Master 注册 Worker
     * 5. 装配能力变更回调、启动上报 bthread 与健康探测，触发启动补报
     *
     * @return true 启动成功或已在运行，false 启动失败、已停止或与停止并发
     */
    bool Start();

    /**
     * @brief 主循环
     *
     * 阻塞运行直到收到退出信号（通过 brpc::IsAskedToQuit() 检测）。
     *
     * @note 必须先调用 Start() 成功后才可调用此方法
     * @see Stop()
     */
    void RunUntilAskedToQuit();

    /**
     * @brief 停止 Worker 并释放资源
     *
     * 按顺序停止 RPC Server、任务/健康状态生产者、事件与快照上报器，最后向 Master 注销 Worker。
     *
     * @note 可重复调用（幂等操作）
     * @see RunUntilAskedToQuit()
     */
    void Stop();

    /** @brief 在线程安全的生命周期锁下读取应用状态 */
    State GetState() const;

private:
    struct StartProgress
    {
        bool serverStarted = false;
        bool registered = false;
        bool snapshotReporterStarted = false;
        bool jobEventDispatcherStarted = false;
        bool healthProbeStarted = false;
        bool taskMonitorStarted = false;
    };

    /** @brief 执行唯一启动 owner 的分阶段启动事务 */
    bool StartImpl(StartProgress* progress);
    /** @brief 按已完成阶段逆序回滚启动事务 */
    void RollbackStart(const StartProgress& progress);
    /** @brief 按固定停机顺序释放完整运行态 */
    void StopImpl(const StartProgress& progress);
    /** @brief 判断测试故障注入是否命中指定阶段 */
    bool ShouldFailStartStage(StartStage stage) const;
    /** @brief 在线程安全状态锁下读取停止请求 */
    bool IsStopRequested() const;
    /** @brief 清空所有向 WorkerApp 发布状态的外部回调 */
    void ClearProducerCallbacks();
    /** @brief 捕获并更新 Plugin 一致性投影 */
    void RefreshPluginSnapshot();
    /** @brief 捕获并更新负载一致性投影 */
    void RefreshLoadSnapshot();

    mutable bthread::Mutex m_lifecycleMutex;
    bthread::ConditionVariable m_lifecycleCondition;
    State m_state = State::kCreated;
    bool m_stopRequested = false;
    std::string m_masterControlAddress;                     ///< Master 地址
    std::string m_workerEndpoint;                           ///< Worker endpoint
    std::string m_workerInstanceId;                         ///< Worker 进程实例标识
    std::string m_masterEpoch;                              ///< 最近确认的 Master 进程标识
    int m_maxConcurrency = 4;                               ///< 最大并发作业数
    std::string m_pluginRuntimeDatabasePath;                ///< 插件运行诊断数据库路径
    std::vector<std::string> m_allowedPluginEndpointHosts;  ///< 允许反连的插件主机
    SnapshotReporterOptions m_snapshotReporterOptions;
    JobEventDispatcherOptions m_jobEventDispatcherOptions;
    std::function<bool(StartStage)> m_failStartStage;

    PluginDirectory m_pluginDirectory;                      ///< Plugin 实例状态权威
    PluginClient m_pluginClient;                            ///< Plugin RPC 客户端
    PluginService m_pluginService;                          ///< Plugin 统一业务入口
    std::unique_ptr<PluginRegistrationRpc> m_registrationRpc;  ///< Plugin 注册 RPC 适配器
    std::unique_ptr<TaskService> m_taskService;            ///< Task 统一业务服务（拥有）
    MasterControlClient m_masterControlClient;   ///< 调度客户端（内联创建）
    std::unique_ptr<brpc::Server> m_rpcServer;   ///< RPC 服务器（拥有）
    std::unique_ptr<TaskRpc> m_taskRpc;          ///< 异步任务 RPC 适配层（拥有）
    std::unique_ptr<SnapshotState> m_snapshotState;
    std::unique_ptr<SnapshotReporter> m_snapshotReporter;
    std::unique_ptr<JobEventDispatcher> m_jobEventDispatcher;
};

/**
 * @brief Worker 进程级配置（应用选项 + 日志配置）
 *
 * 由 main() 经 LoadWorkerProcessConfig 从 YAML 一次性构建，appOptions 传入 WorkerApp，
 * logging 传入日志初始化。
 */
struct WorkerProcessConfig
{
    WorkerApp::Options appOptions;
    log::LogConfig logging;
};

/** @brief 从 YAML 构建类型化 Worker 配置 */
WorkerProcessConfig LoadWorkerProcessConfig(const std::filesystem::path& path);

}  // namespace dcp

#endif  // DCP_WORKER_WORKER_APP_H

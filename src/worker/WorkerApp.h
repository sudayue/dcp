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
 * 1. 构造：初始化配置，创建 WorkerComponent、WorkerSchedulerClient
 * 2. Start()：连接 Master、启动 RPC Server、注册 Worker
 * 3. RunUntilAskedToQuit()：阻塞运行直到退出信号
 * 4. Stop()：停止 RPC Server、注销 Worker、清理运行时
 *
 * @see dcp::WorkerSchedulerClient
 * @see dcp::WorkerComponent
 */

#ifndef DCP_WORKER_WORKER_APP_H
#define DCP_WORKER_WORKER_APP_H

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <bthread/bthread.h>

#include "Log/LogConfig.h"
#include "Runtime/WorkerSchedulerClient.h"
#include "Service/WorkerExecutionServiceImpl.h"
#include "WorkerComponent.h"
#include "plugins/PluginConstants.h"

namespace dcp {

inline constexpr const char* kDefaultWorkerMasterControlAddress = "127.0.0.1:8711";
inline constexpr const char* kDefaultWorkerEndpoint = "127.0.0.1:8720";
inline constexpr int kDefaultWorkerMaxConcurrency = 4;
inline constexpr const char* kDefaultWorkerPluginDatabasePath = "data/plugins.db";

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
        std::string pluginDatabasePath;    ///< 插件描述数据库路径
        std::vector<std::string> allowedPluginEndpointHosts;                       ///< 允许反连的插件主机或 DNS 后缀
        std::int64_t pluginLeaseTtlMs = kDefaultPluginLeaseTtlMs;                  ///< 插件租约 TTL（ms），生产 30s
        std::int64_t healthProbeIntervalMs = kDefaultWorkerHealthProbeIntervalMs;  ///< 健康探测周期（ms），生产 30s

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
              pluginDatabasePath(kDefaultWorkerPluginDatabasePath)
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
     * @return true 启动成功或重复启动，false 启动失败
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
     * 按顺序停止各组件：
     * 1. 停止 RPC Server
     * 2. 向 Master 注销 Worker
     *
     * @note 可重复调用（幂等操作）
     * @see RunUntilAskedToQuit()
     */
    void Stop();

private:
    /// 通知上报 bthread 有算法变更待上报（去抖合并），调用方立即返回。
    /// 由插件 RegisterPlugin/UnregisterPlugin 回调、执行期驱逐、健康探测驱逐触发。
    void NotifyAlgorithmsChanged();

    /// 启动常驻上报 bthread（Start 中调用一次）
    void StartReportBthread();

    /// 停止并 join 上报 bthread（Stop 中调用，保证不访问已析构成员 → 修 UAF）
    void StopReportBthread();

    /// 上报 bthread 入口：条件变量阻塞等待事件 → 去抖 → 全量上报，
    /// 失败按指数退避重试（覆盖 Master 后启动 / 重启 / 持续不可达）。
    static void* ReportAlgorithmsRoutine(void* arg);

    std::atomic<bool> m_started{false};                     ///< 启动状态标志
    std::string m_masterControlAddress;                     ///< Master 地址
    std::string m_workerEndpoint;                           ///< Worker endpoint
    std::string m_workerInstanceId;                         ///< Worker 进程实例标识
    std::string m_masterEpoch;                              ///< 最近确认的 Master 进程标识
    int m_maxConcurrency = 4;                               ///< 最大并发作业数
    std::string m_pluginDatabasePath;                       ///< 插件描述数据库路径
    std::vector<std::string> m_allowedPluginEndpointHosts;  ///< 允许反连的插件主机

    WorkerComponent m_workerComponent;                                     ///< 插件自注册与执行内核
    WorkerSchedulerClient m_schedulerClient;                               ///< 调度客户端（内联创建）
    std::unique_ptr<brpc::Server> m_rpcServer;                             ///< RPC 服务器（拥有）
    std::unique_ptr<WorkerExecutionServiceImpl> m_workerExecutionService;  ///< 异步任务 RPC 服务（拥有）

    // 算法上报（常驻 bthread + 条件变量 + 退避）
    bthread::Mutex m_reportMutex;
    bthread::ConditionVariable m_reportCv;
    bool m_reportPending{false};                ///< 有待上报的变更
    std::atomic<bool> m_reportStopping{false};  ///< Stop 标志，bthread 检测后退出
    bool m_reportStarted{false};                ///< bthread 是否已启动
    bthread_t m_reportBthread{};                ///< 上报 bthread 句柄，Stop 时 join
    std::uint64_t m_snapshotRevision{0};        ///< 当前插件快照单调 revision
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

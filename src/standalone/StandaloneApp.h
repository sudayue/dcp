/**
 * @file StandaloneApp.h
 * @brief 单机模式应用（统一架构）
 *
 * 复用 JobManager，通过 WorkerComponentAdapter 实现本地执行与查询。
 * 与分布式模式共享完全相同的业务逻辑。
 *
 * @section standalone_unified 统一架构
 *
 * StandaloneApp 本质上是 Master + Worker 同进程组合：
 * - 复用 JobManager 的所有业务逻辑
 * - 通过 WorkerComponentAdapter 提供 Master 应用接口
 * - 插件通过 RegisterPlugin RPC 自注册到 WorkerComponent
 *
 * WorkerComponent 以 shared_ptr 共享所有权：StandaloneApp 与 JobDispatcher 各持一份，
 * 引用计数保证在飞 bthread 排空前 WorkerComponent 不会析构，避免关停时序悬垂指针。
 *
 * @see JobManager
 * @see WorkerComponent
 */

#ifndef DCP_STANDALONE_STANDALONE_APP_H
#define DCP_STANDALONE_STANDALONE_APP_H

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include <brpc/server.h>

#include "MasterHttp.pb.h"

namespace dcp {

inline constexpr int kDefaultStandalonePort = 8710;
inline constexpr int kDefaultStandaloneMaxCompletedJobs = 100;
inline constexpr const char* kDefaultStandalonePluginDatabasePath = "data/plugins.db";

class JobManager;
class MasterHttpGateway;
class RouteJobCoordinator;
class WorkerComponent;
class WorkerComponentAdapter;
class WorkerDirectory;

/**
 * @class StandaloneApp
 * @brief 单机模式应用管理器
 *
 * 管理单机模式进程的完整生命周期。
 * 内部组合 JobManager + WorkerComponent 实现本地执行。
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
        int port;                                             ///< HTTP 服务端口
        int maxCompletedJobs;                                 ///< 已完成作业最大缓存数（0=不限）
        std::string pluginDatabasePath;                       ///< 插件描述数据库路径
        std::vector<std::string> allowedPluginEndpointHosts;  ///< 允许反连的插件主机或 DNS 后缀

        Options()
            : port(kDefaultStandalonePort),
              maxCompletedJobs(kDefaultStandaloneMaxCompletedJobs),
              pluginDatabasePath(kDefaultStandalonePluginDatabasePath)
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
     * 2. 解压 ZIP 插件包并扫描元数据
     * 3. 创建 WorkerComponentAdapter 并构造 JobManager
     * 4. 启动 HTTP/RPC Server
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
    JobManager* GetMasterService();

private:
    Options m_options;
    std::atomic<bool> m_started{false};
    std::unique_ptr<JobManager> m_masterService;
    std::unique_ptr<MasterHttpGateway> m_httpGateway;
    std::unique_ptr<WorkerDirectory> m_workerDirectory;
    std::unique_ptr<RouteJobCoordinator> m_routeJobCoordinator;
    std::shared_ptr<WorkerComponent> m_workerComponent;
    std::shared_ptr<WorkerComponentAdapter> m_workerAdapter;
    std::unique_ptr<brpc::Server> m_server;
    std::uint64_t m_localSnapshotRevision = 0;

    /// 创建 JobManager + WorkerComponent 并注入执行器
    bool InitMasterAndWorker();
    /// 创建 brpc Server 并注册服务
    bool InitServer();
    /// 将本地 Worker 当前能力投影为 Master 可调度快照
    void RefreshLocalSnapshot();
    /// 输出启动日志信息
    void LogStartupInfo();
};

}  // namespace dcp

#endif  // DCP_STANDALONE_STANDALONE_APP_H

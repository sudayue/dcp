/**
 * @file StandaloneApp.h
 * @brief 单机模式应用（统一架构）
 *
 * 复用 MasterServiceImpl，通过注入 LocalJobExecutor 实现本地执行。
 * 与分布式模式共享完全相同的业务逻辑。
 *
 * @section standalone_unified 统一架构
 *
 * StandaloneApp 本质上是 MasterApp + LocalJobExecutor 的组合：
 * - 复用 MasterServiceImpl 的所有业务逻辑
 * - 通过 SetExecutor 注入 LocalJobExecutor
 * - 无 RPC 开销，算法直接在进程内执行
 *
 * @see MasterServiceImpl
 * @see LocalJobExecutor
 */

#ifndef DCP_STANDALONE_STANDALONE_APP_H
#define DCP_STANDALONE_STANDALONE_APP_H

#include <atomic>
#include <memory>
#include <string>

#include <brpc/server.h>

#include "config/AppConfig.h"
#include "scheduler.pb.h"

namespace dcp {

// 前向声明
class MasterServiceImpl;
class PluginRuntime;
class PluginWatcher;
class WorkerComponent;

/**
 * @class StandaloneApp
 * @brief 单机模式应用管理器
 *
 * 管理单机模式进程的完整生命周期。
 * 内部组合 MasterServiceImpl + LocalJobExecutor 实现本地执行。
 */
class StandaloneApp {
public:
    /**
     * @struct Options
     * @brief 单机应用配置选项
     */
    struct Options {
        int port;                    ///< HTTP 服务端口
        int maxCompletedJobs;        ///< 已完成作业最大缓存数（0=不限）
        std::string loggingLevel;    ///< 日志级别
        std::string loggingDir;      ///< 日志目录

        Options()
            : port(kDefaultMasterPort)
            , maxCompletedJobs(kDefaultMaxCompletedJobs)
            , loggingLevel("INFO")
            , loggingDir(kDefaultLoggingDir) {}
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
     * 2. 创建 PluginRuntimeDylib
     * 3. 创建 MasterServiceImpl 并注入 LocalJobExecutor
     * 4. 启动 HTTP Server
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
     * 优雅停止 HTTP Server 并释放资源。
     *
     * @note 可重复调用（幂等操作）
     */
    void Stop();

    /**
     * @brief 查询作业状态
     */
    void QueryJob(const std::string& jobId,
                  dcp::v1::QueryJobResponse* response);

    /**
     * @brief 获取内部服务实例（供 StandaloneApp 的子组件或内省使用）
     */
    MasterServiceImpl* GetMasterService();

private:
    Options m_options;
    std::atomic<bool> m_started{false};
    std::unique_ptr<PluginRuntime> m_runtime;
    std::unique_ptr<MasterServiceImpl> m_masterService;
    std::unique_ptr<WorkerComponent> m_workerComponent;
    std::unique_ptr<brpc::Server> m_server;
    std::unique_ptr<PluginWatcher> m_pluginWatcher;

    /// 创建 dlopen 运行时并扫描插件目录
    bool InitPluginRuntime();
    /// 创建 MasterServiceImpl + WorkerComponent 并注入执行器
    bool InitMasterAndWorker();
    /// 创建 brpc Server 并注册服务
    bool InitServer();
    /// 启动插件热加载监控
    void InitPluginWatcher();
    /// 输出启动日志信息
    void LogStartupInfo();
};

}  // namespace dcp

#endif  // DCP_STANDALONE_STANDALONE_APP_H

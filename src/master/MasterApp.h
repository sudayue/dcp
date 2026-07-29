/**
 * @file MasterApp.h
 * @brief Master 进程生命周期管理头文件
 *
 * 负责 Master 进程的启动、运行和停止，装配 Worker 路由、Job 管理、两个 Gateway 和两个 brpc::Server。
 * 是 Master 进程的顶层管理类。
 *
 * @section master_app_design 设计原理
 *
 * MasterApp 采用 RAII 模式管理资源：
 * - 构造时保存配置并创建 WorkerDirectory
 * - Start() 注册服务并启动服务器
 * - RunUntilAskedToQuit() 阻塞等待退出信号
 * - Stop() 优雅停止服务器
 * - 析构时自动调用 Stop()
 *
 * @section master_app_restful RESTful 路由映射
 *
 * HTTP 请求路径到服务方法的映射（Gateway 会校验各入口的 HTTP Method）：
 * - POST /api/dcp/v1/plugins/{route_key}/calculate -> Calculate（同步原始载荷入口）
 * - POST /api/dcp/v1/jobs/calculate -> Calculate（兼容 id + input_payload 的旧同步入口）
 * - POST /api/dcp/v1/plugins/{route_key}/jobs -> SubmitJob（异步原始载荷入口）
 * - GET /api/dcp/v1/jobs/{job_id} -> QueryJob（查询任务状态）
 * - GET /api/dcp/v1/jobs/status -> QueryJob（兼容 query string 形式的 job_id）
 * - GET /api/dcp/v1/algorithms -> ListAlgorithms（列出可用算法）
 * - GET /api/dcp/v1/models -> ListModels（列出 ZIP 插件模型元数据）
 *
 * @see dcp::JobManager
 */

#ifndef DCP_MASTER_MASTER_APP_H
#define DCP_MASTER_MASTER_APP_H

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>

#include <brpc/server.h>

#include "Gateway/MasterHttpGateway.h"
#include "Gateway/WorkerControlGateway.h"
#include "Job/JobRegistry.h"
#include "Log/LogConfig.h"
#include "Scheduler/WorkerChannelPool.h"
#include "Worker/WorkerDirectory.h"

namespace dcp {

class JobManager;
class WorkerClient;
class WorkerRouter;
class WorkerSessionInvalidator;

inline constexpr int kDefaultMasterHttpPort = 8710;
inline constexpr int kDefaultMasterControlPort = 8711;

/** @brief Master 分布式装配配置 */
struct MasterInitConfig
{
    WorkerChannelOptions channel;
    WorkerDirectoryOptions workerDirectory;
    JobRegistryOptions jobRegistry;
};

/**
 * @brief Master 进程启动配置
 *
 * 替代原 gflags（--port），由 main() 从 YAML 加载后传入。
 */
struct MasterAppOptions
{
    int port = kDefaultMasterHttpPort;
    int workerControlPort = kDefaultMasterControlPort;
    MasterInitConfig masterConfig;
};

/**
 * @brief Master 进程级配置（应用选项 + 日志配置）
 *
 * 由 main() 经 LoadMasterProcessConfig 从 YAML 一次性构建，appOptions 传入 MasterApp，
 * logging 传入日志初始化。
 */
struct MasterProcessConfig
{
    MasterAppOptions appOptions;
    log::LogConfig logging;
};

/** @brief 从 YAML 构建类型化 Master 配置 */
MasterProcessConfig LoadMasterProcessConfig(const std::filesystem::path& path);

/**
 * @class MasterApp
 * @brief Master 进程生命周期管理器
 *
 * 管理 Master 进程的完整生命周期，包括：
 * - MasterHttpGateway 与北向 Server
 * - WorkerControlGateway 与南向 Server
 * - WorkerRouter 与 JobManager 路由作业模块
 *
 * @section master_app_usage 使用示例
 *
 * @code
 * dcp::MasterApp app(8710);
 * if (!app.Start()) {
 *     std::cerr << "Failed to start" << std::endl;
 *     return 1;
 * }
 * app.RunUntilAskedToQuit();  // 阻塞直到收到 SIGINT/SIGTERM
 * @endcode
 */
class MasterApp
{
public:
    /**
     * @brief 构造函数
     *
     * 配置从 MasterAppOptions 传入，由组合根传递给 Worker Channel 管理组件。
     *
     * @param opts 启动配置
     */
    explicit MasterApp(const MasterAppOptions& opts = MasterAppOptions());

    /**
     * @brief 析构函数
     *
     * 自动调用 Stop() 确保服务已停止。
     */
    ~MasterApp();

    /**
     * @brief 启动 Master 服务
     *
     * 分别注册北向服务和 Worker 控制服务，并启动两个 brpc 服务器。
     *
     * @return true 表示成功，false 表示失败
     *
     * @note 如果服务已经启动，此方法会直接返回 true（幂等操作）
     * @note 失败可能原因：端口被占用、服务注册失败等
     */
    bool Start();

    /**
     * @brief 运行直至收到退出信号
     *
     * 阻塞当前线程，持续处理请求直到接收到退出信号（SIGINT/SIGTERM）。
     *
     * @note 必须先调用 Start() 成功后才可调用此方法
     * @see Stop()
     */
    void RunUntilAskedToQuit();

    /**
     * @brief 停止 Master 服务
     *
     * 优雅停止 brpc 服务器，等待所有进行中的请求处理完成。
     *
     * @note 多次调用是安全的
     * @see RunUntilAskedToQuit()
     */
    void Stop();

    /** @brief 检查 Worker 是否已登记，供系统测试与运行时内省 */
    bool IsWorkerRegistered(const std::string& endpoint) const;

private:
    MasterAppOptions m_opts;             ///< 启动配置
    std::atomic<bool> m_started{false};  ///< 启动状态标志
    bool m_componentsInitialized{false};
    std::unique_ptr<WorkerDirectory> m_workerDirectory;
    std::unique_ptr<JobRegistry> m_jobRegistry;
    std::unique_ptr<WorkerSessionInvalidator> m_sessionInvalidator;
    std::unique_ptr<WorkerChannelPool> m_workerChannelPool;
    std::unique_ptr<WorkerClient> m_workerClient;
    std::unique_ptr<WorkerRouter> m_workerRouter;
    std::unique_ptr<JobManager> m_jobManager;
    std::unique_ptr<MasterHttpGateway> m_httpGateway;
    std::unique_ptr<WorkerControlGateway> m_workerControlGateway;
    std::unique_ptr<brpc::Server> m_httpServer = std::make_unique<brpc::Server>();           ///< 北向服务器
    std::unique_ptr<brpc::Server> m_workerControlServer = std::make_unique<brpc::Server>();  ///< Worker 控制服务器
};

}  // namespace dcp

#endif  // DCP_MASTER_MASTER_APP_H

/**
 * @file MasterApp.h
 * @brief Master 进程生命周期管理头文件
 *
 * 负责 Master 进程的启动、运行和停止，装配 WorkerService、WorkerClient、
 * HttpGateway、JobService、MasterControlV2Rpc、北向 HttpServer（cpp-httplib）
 * 和南向 brpc::Server（MasterControlV2Rpc）。
 * 是 Master 进程的顶层管理类。
 *
 * @section master_app_design 设计原理
 *
 * MasterApp 采用 RAII 模式管理资源：
 * - 构造时保存配置
 * - Start() 创建组件、注册服务并启动服务器
 * - RunUntilAskedToQuit() 阻塞等待退出信号
 * - Stop() 优雅停止服务器
 * - 析构时自动调用 Stop()
 *
 * @section master_app_restful RESTful 路由映射
 *
 * HTTP 请求路径到处理方法的映射（Gateway 会校验各入口的 HTTP Method）：
 * - POST /api/dcp/v1/plugins/{route_key}/calculate -> Calculate（同步原始载荷入口）
 * - POST /api/dcp/v1/jobs/calculate -> Calculate（兼容 id + input_payload 的旧同步入口）
 * - POST /api/dcp/v1/plugins/{route_key}/jobs -> SubmitJob（异步原始载荷入口）
 * - GET /api/dcp/v1/jobs/{job_id} -> QueryJob（查询任务状态）
 * - GET /api/dcp/v1/jobs/status -> QueryJob（兼容 query string 形式的 job_id）
 * - GET /api/dcp/v1/plugins -> ListPlugins（列出逻辑 Plugin，唯一 discovery 入口）
 * - GET /status -> HttpServer 内建就绪探针
 *
 * @see dcp::JobService
 */

#ifndef DCP_MASTER_APP_MASTER_APP_H
#define DCP_MASTER_APP_MASTER_APP_H

#include <memory>
#include <mutex>
#include <string>

#include <brpc/server.h>

#include "Job/JobRegistry.h"
#include "Job/JobService.h"
#include "Runtime/RuntimeDb.h"
#include "Worker/MasterControlV2Rpc.h"
#include "Worker/WorkerClient.h"
#include "Worker/WorkerProbeClient.h"
#include "Worker/WorkerService.h"

namespace dcp {

// 前向声明：北向网关与 httplib 封装的完整类型仅在 MasterApp.cpp 中使用
class HttpGateway;
class HttpServer;

inline constexpr int kDefaultMasterHttpPort = 8710;
inline constexpr int kDefaultMasterControlPort = 8711;
/// 北向 HTTP 工作线程数：须大于同步 calculate 在途上限，为探针与短请求保留线程余量
inline constexpr int kDefaultMasterHttpWorkerThreads = 32;

/** @brief Master 到 Worker 的 RPC Channel 超时配置 */
struct MasterChannelOptions
{
    int connectTimeoutMs = 3000;
    int timeoutMs = 120000;
    int probeTimeoutMs = 1000;
};

/** @brief Master 分布式装配配置 */
struct MasterInitConfig
{
    MasterChannelOptions channel;
    WorkerServiceOptions workerService;
    JobRegistryOptions jobRegistry;
    JobServiceOptions jobService;
    RuntimeDbOptions runtimeDb;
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
    int httpWorkerThreads = kDefaultMasterHttpWorkerThreads;
    MasterInitConfig masterConfig;
    bool readyOnStart = true;  ///< 分布式 Master 启动完成后自动发布 ready；Standalone 延迟到 Worker 就绪
};

/**
 * @class MasterApp
 * @brief Master 进程生命周期管理器
 *
 * 管理 Master 进程的完整生命周期，包括：
 * - HttpGateway 与北向 Server
 * - MasterControlV2Rpc 与南向 Server
 * - WorkerService + WorkerClient + JobService 路由作业模块
 * - RuntimeDb 运维投影
 *
 * @section master_app_usage 使用示例
 *
 * @code
 * dcp::MasterAppOptions options;
 * options.port = 8710;
 * dcp::MasterApp app(options);
 * if (!app.Start()) {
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
     * 注册南向 Worker 控制服务，并分别启动北向 HttpServer 与南向 brpc 服务器。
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
     * 优雅停止北向 HttpServer 与南向 brpc 服务器，等待所有进行中的请求处理完成。
     *
     * @note 多次调用是安全的
     * @see RunUntilAskedToQuit()
     */
    void Stop();

    /**
     * @brief 更新当前进程的运维 ready 投影
     * @return RuntimeDb 不可用时按投影降级语义返回 true；实际写入失败返回 false
     */
    bool SetReady(bool ready);

    /** @brief 检查 Worker 是否已登记，供系统测试与运行时内省 */
    bool IsWorkerRegistered(const std::string& endpoint) const;

private:
    enum class State
    {
        kStopped,
        kStarting,
        kRunning,
        kStopping,
    };

    void BuildLocked();
    bool RegisterLocked();
    bool StartServicesLocked();
    bool SetReadyLocked(bool ready);
    void ResetLocked();

    MasterAppOptions m_opts;
    mutable std::mutex m_lifecycleMutex;
    State m_state = State::kStopped;
    bool m_httpStarted = false;
    bool m_workerControlStarted = false;
    std::unique_ptr<RuntimeDb> m_runtimeDb;
    std::unique_ptr<JobRegistry> m_jobRegistry;
    std::unique_ptr<WorkerService> m_workerService;
    std::unique_ptr<WorkerClient> m_workerClient;
    std::unique_ptr<WorkerProbeClient> m_probeClient;
    std::unique_ptr<JobService> m_jobService;
    std::unique_ptr<HttpGateway> m_httpGateway;
    std::unique_ptr<MasterControlV2Rpc> m_masterControlV2Rpc;
    std::unique_ptr<HttpServer> m_httpServer;
    std::shared_ptr<brpc::Server> m_workerControlServer;
};

}  // namespace dcp

#endif  // DCP_MASTER_APP_MASTER_APP_H

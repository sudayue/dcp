/**
 * @file MasterApp.h
 * @brief Master 进程生命周期管理头文件
 *
 * 负责 Master 进程的启动、运行和停止，持有 MasterServiceImpl（统一服务适配器）和 brpc::Server。
 * 是 Master 进程的顶层管理类。
 *
 * @section master_app_design 设计原理
 *
 * MasterApp 采用 RAII 模式管理资源：
 * - 构造时创建 MasterServiceImpl 和 brpc::Server
 * - Start() 注册服务并启动服务器
 * - RunUntilAskedToQuit() 阻塞等待退出信号
 * - Stop() 优雅停止服务器
 * - 析构时自动调用 Stop()
 *
 * @section master_app_restful RESTful 路由映射
 *
 * HTTP 请求路径到服务方法的映射（brpc 不限制 HTTP Method，所有 URL 对所有 Method 开放）：
 * - /api/dcp/v1/jobs/calculate -> Calculate（同步计算，阻塞直到返回结果）
 * - /api/dcp/v1/jobs/submit -> SubmitJob（异步提交任务）
 * - /api/dcp/v1/jobs/status -> QueryJob（查询任务状态，通过 query string 传 job_id）
 * - /api/dcp/v1/algorithms -> ListAlgorithms（列出可用算法）
 * - /api/dcp/v1/models -> ListModels（列出 ZIP 插件模型元数据）
 *
 * @see dcp::MasterServiceImpl
 */

#ifndef DCP_MASTER_MASTER_APP_H
#define DCP_MASTER_MASTER_APP_H

#include <atomic>
#include <string>

#include "compat/MemoryCompat.h"

#include <brpc/server.h>

#include "service/MasterServiceImpl.h"

namespace dcp {

/**
 * @brief Master 进程启动配置
 *
 * 替代原 gflags（--port），由 main() 从 YAML 加载后传入。
 */
struct MasterAppOptions {
    int port = kDefaultMasterPort;
    MasterInitConfig masterConfig;
};

/**
 * @class MasterApp
 * @brief Master 进程生命周期管理器
 *
 * 管理 Master 进程的完整生命周期，包括：
 * - MasterServiceImpl 统一服务适配器（同时支持北向 HTTP 和南向 RPC）
 * - brpc::Server 网络服务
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
class MasterApp {
public:
    /**
     * @brief 构造函数
     *
     * 配置从 MasterAppOptions 传入，Init() 时传递给 MasterServiceImpl。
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
     * 注册统一服务并启动 brpc 服务器。
     *
     * @param executor 可选，注入后 Init() 进入 STANDALONE 模式（本地执行）；
     *                 传 nullptr 或不传则进入 DISTRIBUTED 模式（RPC 分发到 Worker）
     * @return true 表示成功，false 表示失败
     *
     * @note 如果服务已经启动，此方法会直接返回 true（幂等操作）
     * @note 失败可能原因：端口被占用、服务注册失败等
     */
    bool Start(std::unique_ptr<JobExecutor> executor = nullptr);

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

    /**
     * @brief 获取内部服务实例（供测试和内省使用）
     */
    MasterServiceImpl& GetMasterServiceImpl() { return *m_masterServiceImpl; }

private:
    MasterAppOptions m_opts;                                                                        ///< 启动配置
    std::atomic<bool> m_started{false};                                                             ///< 启动状态标志
    std::unique_ptr<brpc::Server> m_server = dcp::make_unique<brpc::Server>();                      ///< brpc 服务器
    std::unique_ptr<MasterServiceImpl> m_masterServiceImpl = dcp::make_unique<MasterServiceImpl>(); ///< 统一服务适配器(HTTP + RPC)
};

}  // namespace dcp

#endif  // DCP_MASTER_MASTER_APP_H

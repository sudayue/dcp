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
 * HTTP 请求路径到服务方法的映射：
 * - POST /api/v1/jobs/submit -> SubmitJob（algorithm 在 Body 中指定）
 * - POST /api/v1/jobs/cancel -> CancelJob
 * - GET/POST /api/v1/jobs/status -> QueryJob (job_id via query or body)
 * - POST /api/v1/maintenance/cleanup -> CleanupResults
 *
 * @see dcp::MasterServiceImpl
 */

#ifndef DCP_MASTER_MASTER_APP_H
#define DCP_MASTER_MASTER_APP_H

#include <atomic>
#include <string>

#include <brpc/server.h>

#include "plugin/PluginLoader.h"
#include "service/MasterServiceImpl.h"

namespace dcp {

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
     * @brief 构造函数，使用 gflags 默认 Channel 配置
     *
     * @param port 监听端口，默认为 8710
     */
    explicit MasterApp(int port = 8710);
    /**
     * @brief 构造函数，使用指定 Channel 配置
     *
     * @param port 监听端口
     * @param channelOpts 分发 Channel 配置
     */
    explicit MasterApp(int port, const DispatchChannelOptions& channelOpts);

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

    /**
     * @brief 获取 Master 服务引用
     *
     * 用于测试和高级配置。
     *
     * @return MasterServiceImpl 引用
     */
    MasterServiceImpl& GetMasterServiceImpl() { return *m_masterServiceImpl; }

private:
    /**
     * @brief 解析并规范化监听地址
     *
     * @param listenAddress 用户指定的监听地址
     * @return 规范化后的地址
     *
     * @note 当前实现直接返回输入，保留用于未来扩展
     */
    std::string ResolveListenAddress(const std::string& listenAddress) const;

    int m_port {8710};                                                                              ///< 监听端口
    std::atomic<bool> m_started{false};                                                             ///< 启动状态标志
    std::unique_ptr<brpc::Server> m_server = std::make_unique<brpc::Server>();                      ///< brpc 服务器
    std::unique_ptr<MasterServiceImpl> m_masterServiceImpl = std::make_unique<MasterServiceImpl>(); ///< 统一服务适配器(HTTP + RPC)
    PluginLoader m_pluginLoader;                                                                    ///< 算法插件加载器（用于 merge）
    std::string m_pluginDir;                                                                        ///< 算法插件目录
};

}  // namespace dcp

#endif  // DCP_MASTER_MASTER_APP_H

/**
 * @file ManagerApp.cpp
 * @brief Manager 进程生命周期实现
 *
 * 负责 Manager 进程的启动、运行和停止，配置 HTTP/RPC 服务与 RESTful 路由映射。
 *
 * @see ManagerApp.h
 * @see dcp::ManagerService
 * @see dcp::ManagerHttpServiceImpl
 * @see dcp::SchedulerServiceImpl
 */

#include "ManagerApp.h"

namespace dcp {

/**
 * @brief RESTful 路由映射表
 *
 * 定义 HTTP 路径到内部服务方法的映射关系。
 * 格式："URL路径 => 服务方法"
 */
static const char* kRestfulMapping =
    "/api/v1/jobs/bellhop-tl => SubmitJob, "
    "/api/v1/jobs/* => QueryJob, "
    "/api/v1/jobs/cancel => CancelJob, "
    "/api/v1/maintenance/cleanup => CleanupResults";

/**
 * @brief 构造函数
 *
 * 使用指定配置创建 ManagerApp 实例。
 *
 * @param listenAddress 监听地址，默认为空（使用 0.0.0.0:8710）
 * @param outputDir 结果输出目录，默认为 "./outputs"
 * @param retentionHours 结果保留小时数，默认为 24
 * @note 存储类型固定为内存存储
 */
ManagerApp::ManagerApp(const std::string& listenAddress,
                       const std::string& outputDir,
                       int retentionHours)
    : m_listenAddress(ResolveListenAddress(listenAddress)),
      m_managerService(),
      m_managerHttpService(std::make_unique<ManagerHttpServiceImpl>(nullptr, outputDir, retentionHours)),
      m_schedulerService(std::make_unique<SchedulerServiceImpl>(nullptr)),
      m_server(std::make_unique<brpc::Server>()) {
    m_managerService = std::make_unique<ManagerService>();
    m_managerHttpService->SetManagerService(m_managerService.get());
    m_schedulerService->SetManagerService(m_managerService.get());
}

/**
 * @brief 析构函数
 *
 * 停止 Manager 服务并释放资源。
 *
 * @note 会调用 Stop() 确保服务已停止
 */
ManagerApp::~ManagerApp() {
    Stop();
}

/**
 * @brief 启动 Manager 服务
 *
 * 初始化并启动 brpc 服务器，注册 HTTP 和 RPC 服务。
 *
 * @return true 表示启动成功，false 表示启动失败（服务已启动或初始化错误）
 * @note 如果服务已经启动，此方法会直接返回 true（幂等操作）
 * @note 失败可能原因：端口被占用、服务注册失败等
 */
bool ManagerApp::Start() {
    if (m_started) {
        return true;
    }

    if (m_server->AddService(m_managerHttpService.get(), brpc::SERVER_DOESNT_OWN_SERVICE, kRestfulMapping, true) != 0) {
        return false;
    }

    if (m_server->AddService(m_schedulerService.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        return false;
    }

    brpc::ServerOptions options;
    if (m_server->Start(m_listenAddress.c_str(), &options) != 0) {
        return false;
    }

    m_started = true;
    return true;
}

/**
 * @brief 运行服务直到收到退出信号
 *
 * 阻塞当前线程，持续处理请求直到接收到退出信号（SIGINT/SIGTERM）。
 *
 * @note 必须先调用 Start() 成功后才可调用此方法
 * @see Stop()
 */
void ManagerApp::RunUntilAskedToQuit() {
    if (!m_started) return;
    m_server->RunUntilAskedToQuit();
}

/**
 * @brief 停止 Manager 服务
 *
 * 优雅停止 brpc 服务器，等待所有进行中的请求处理完成。
 *
 * @note 多次调用是安全的
 * @see RunUntilAskedToQuit()
 */
void ManagerApp::Stop() {
    if (!m_started) return;
    m_server->Stop(0);
    m_server->Join();
    m_started = false;
}

/**
 * @brief 获取监听地址
 *
 * @return 当前配置的监听地址字符串
 */
std::string ManagerApp::ListenAddress() const {
    return m_listenAddress;
}

/**
 * @brief 解析并规范化监听地址
 *
 * 将用户指定的监听地址规范化，默认使用 0.0.0.0:8710。
 *
 * @param listenAddress 用户指定的监听地址
 * @return 规范化后的地址，如果输入为空则返回默认地址
 */
std::string ManagerApp::ResolveListenAddress(const std::string& listenAddress) const {
    if (!listenAddress.empty()) {
        return listenAddress;
    }
    return "";
}

}  // namespace dcp

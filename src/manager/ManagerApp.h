/**
 * @file ManagerApp.h
 * @brief Manager 进程生命周期管理头文件
 *
 * 负责 Manager 进程的启动、运行和停止，持有 ManagerService、HTTP 适配器、
 * 南向 RPC 适配器和 brpc::Server。
 *
 * @see dcp::ManagerService
 * @see dcp::ManagerHttpServiceImpl
 * @see dcp::SchedulerServiceImpl
 */

#ifndef DCP_MANAGER_MANAGER_APP_H
#define DCP_MANAGER_MANAGER_APP_H

#include <string>

#include "brpc/server.h"

#include "ManagerHttpServiceImpl.h"
#include "ManagerService.h"
#include "SchedulerServiceImpl.h"

namespace dcp {

/**
 * @class ManagerApp
 * @brief Manager 进程生命周期管理器
 *
 * 管理 Manager 进程的完整生命周期，包括：
 * - ManagerService 核心服务
 * - ManagerHttpServiceImpl 北向 HTTP 适配
 * - SchedulerServiceImpl 南向 RPC 适配（Worker 注册、心跳、结果上报）
 * - brpc::Server 网络服务
 */
class ManagerApp {
public:
    /**
     * @brief 构造函数
     * @param listenAddress 监听地址，默认为空（使用 0.0.0.0:8710）
     * @param outputDir 结果输出目录，默认为 "./outputs"
     * @param retentionHours 结果保留小时数，默认为 24
     */
    explicit ManagerApp(const std::string& listenAddress = "",
                        const std::string& outputDir = "./outputs",
                        int retentionHours = 24);

    /**
     * @brief 析构函数
     */
    ~ManagerApp();

    /**
     * @brief 启动 Manager 服务
     * @return true 表示成功，false 表示失败
     */
    bool Start();

    /**
     * @brief 运行直至收到退出信号
     */
    void RunUntilAskedToQuit();

    /**
     * @brief 停止 Manager 服务
     */
    void Stop();

    /**
     * @brief 获取监听地址
     * @return 监听地址字符串
     */
    std::string ListenAddress() const;

    /**
     * @brief 获取 Manager 核心服务引用
     * @return ManagerService 引用
     */
    ManagerService& GetManagerService() { return *m_managerService; }

private:
    /**
     * @brief 解析并规范化监听地址
     * @param listenAddress 用户指定的监听地址
     * @return 规范化后的地址
     */
    std::string ResolveListenAddress(const std::string& listenAddress) const;

    bool m_started {false};                                             ///< 是否已启动
    std::string m_listenAddress {"0.0.0.0:8710"};                       ///< 监听地址
    std::unique_ptr<ManagerService> m_managerService;                   ///< 核心服务
    std::unique_ptr<ManagerHttpServiceImpl> m_managerHttpService;       ///< HTTP 服务适配器
    std::unique_ptr<SchedulerServiceImpl> m_schedulerService;           ///< 南向 RPC 服务适配器
    std::unique_ptr<brpc::Server> m_server;                             ///< brpc 服务器
};

}  // namespace dcp

#endif  // DCP_MANAGER_MANAGER_APP_H

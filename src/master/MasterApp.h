/**
 * @file MasterApp.h
 * @brief Master 进程生命周期管理头文件
 *
 * 负责 Master 进程的启动、运行和停止，持有 MasterServiceImpl（统一服务适配器）和 brpc::Server。
 *
 * @see dcp::MasterServiceImpl
 */

#ifndef DCP_MASTER_MASTER_APP_H
#define DCP_MASTER_MASTER_APP_H

#include <atomic>
#include <string>

#include <brpc/server.h>

#include "service/MasterServiceImpl.h"

namespace dcp {

/**
 * @class MasterApp
 * @brief Master 进程生命周期管理器
 *
 * 管理 Master 进程的完整生命周期，包括：
 * - MasterServiceImpl 统一服务适配器（同时支持北向 HTTP 和南向 RPC）
 * - brpc::Server 网络服务
 */
class MasterApp {
public:
    /**
     * @brief 构造函数
     * @param port 监听端口，默认为空（使用8710）
     * @param channelOpts 分发 Channel 配置，nullptr 使用生产默认
     */
    explicit MasterApp(int port = 8710, const DispatchChannelOptions* channelOpts = nullptr);

    /**
     * @brief 析构函数
     */
    ~MasterApp();

    /**
     * @brief 启动 Master 服务
     * @return true 表示成功，false 表示失败
     */
    bool Start();

    /**
     * @brief 运行直至收到退出信号
     */
    void RunUntilAskedToQuit();

    /**
     * @brief 停止 Master 服务
     */
    void Stop();

    /**
     * @brief 获取 Master 核心服务引用
     * @return MasterService 引用
     */
    MasterService& GetMasterService() { return m_masterServiceImpl->GetMasterService(); }

private:
    /**
     * @brief 解析并规范化监听地址
     * @param listenAddress 用户指定的监听地址
     * @return 规范化后的地址
     */
    std::string ResolveListenAddress(const std::string& listenAddress) const;

    std::atomic<bool> m_started{false};
    int m_port {8710};                                                  ///< 监听端口
    std::unique_ptr<MasterServiceImpl> m_masterServiceImpl;            ///< 统一服务适配器(HTTP + RPC)
    ///< brpc 服务器
    std::unique_ptr<brpc::Server> m_server = std::make_unique<brpc::Server>();
};

}  // namespace dcp

#endif  // DCP_MASTER_MASTER_APP_H

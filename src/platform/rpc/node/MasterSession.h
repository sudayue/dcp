/**
 * @file MasterSession.h
 * @brief Worker 到 Master 的控制面会话
 */

#ifndef DCP_PLATFORM_RPC_NODE_MASTER_SESSION_H
#define DCP_PLATFORM_RPC_NODE_MASTER_SESSION_H

#include <memory>
#include <string>

#include "MasterSessionOptions.h"

namespace dcp {

class PluginService;

/**
 * @brief 维护 Worker 注册、心跳和 完整插件发布和容量配置上报
 *
 * ReportPlugins 是唯一 Plugin 控制面集合；心跳失败后重新注册并全量上报。
 */
class MasterSession
{
public:
    explicit MasterSession(MasterSessionOptions options);
    ~MasterSession();

    MasterSession(const MasterSession&) = delete;
    MasterSession& operator=(const MasterSession&) = delete;

    /** @brief 串行启动注册与后台报告；失败回滚，借用 plugins 到 Stop 返回。 */
    bool Start(PluginService& plugins);
    /** @brief 关闭并等待在途控制 RPC 与报告线程；不能从报告线程调用。 */
    void Stop();
    const std::string& InstanceId() const noexcept;
    void NotifyPluginsChanged();
    /** @brief 最近一次成功登记的控制进程代次；未登记或停止时为空。 */
    std::string ControlInstanceId() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_RPC_NODE_MASTER_SESSION_H

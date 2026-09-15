/**
 * @file MasterSession.h
 * @brief Worker 到 Master 的控制面会话（C09.1-04 v2-only）
 */

#ifndef DCP_WORKER_MASTER_MASTER_SESSION_H
#define DCP_WORKER_MASTER_MASTER_SESSION_H

#include <memory>
#include <string>
#include "MasterSessionOptions.h"

namespace dcp {

class PluginService;

/** @brief Worker 控制面会话配置 */

/**
 * @brief 维护 Worker 注册、心跳和 Plugin v2 逻辑投影上报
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

    bool Start(PluginService& plugins);
    void Stop();
    const std::string& InstanceId() const noexcept;
    void NotifyPluginsChanged();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_WORKER_MASTER_MASTER_SESSION_H

#ifndef DCP_PLATFORM_NODE_NODE_SESSION_H
#define DCP_PLATFORM_NODE_NODE_SESSION_H

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "NodeTypes.h"
#include "contracts/PluginRegistration.h"

namespace dcp {

/** @brief 统一节点登记、失租恢复、完整实例报告及退避；不重放业务计算。 */
class NodeSession final
{
public:
    NodeSession(NodeSessionOptions options, NodeSessionPorts ports);
    ~NodeSession();
    NodeSession(const NodeSession&) = delete;
    NodeSession& operator=(const NodeSession&) = delete;
    NodeSession(NodeSession&&) = delete;
    NodeSession& operator=(NodeSession&&) = delete;
    /** @brief 初始登记失败可重试；持有快照读取能力及端口到Stop返回。 */
    using InstanceSnapshotReader = std::function<std::vector<PluginInstanceAdvertisement>()>;
    bool Start(InstanceSnapshotReader capture);
    /** @brief 等待初始登记、后台端口和报告退出；不能从本会话端口调用。 */
    void Stop();
    void NotifyPluginsChanged();
    const std::string& InstanceId() const noexcept;
    /** @brief 最近成功登记的控制代次；未启动或已停止返回空。 */
    std::string ControlInstanceId() const;

private:
    enum class Phase
    {
        kCreated,
        kStarting,
        kRunning,
        kStopping,
        kStopped,
    };

    bool RecoverRegistration();
    bool ReportPlugins();
    void Run() noexcept;

    NodeSessionOptions m_options;
    NodeSessionPorts m_ports;
    InstanceSnapshotReader m_instances;
    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    Phase m_phase = Phase::kCreated;
    bool m_stopRequested = false;
    bool m_reportDirty = true;
    std::uint64_t m_reportGeneration = 1;
    std::uint64_t m_reportSequence = 0;
    std::optional<std::vector<PluginInstanceAdvertisement>> m_lastReport;
    std::string m_controlInstanceId;
    std::thread m_thread;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_NODE_NODE_SESSION_H

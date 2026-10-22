#ifndef DCP_PLATFORM_NODE_NODE_SESSION_H
#define DCP_PLATFORM_NODE_NODE_SESSION_H

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "NodeTypes.h"
#include "contracts/PluginRegistration.h"
#include "infra/memory/MemoryBudget.h"

namespace dcp {

/** @brief 统一节点登记、失租恢复、完整实例报告及退避；不重放业务计算。 */
class NodeSession final
{
public:
    NodeSession(
        NodeSessionOptions options, NodeSessionPorts ports, std::shared_ptr<memory::MemoryBudget> memoryBudget = {}
    );
    ~NodeSession();
    NodeSession(const NodeSession&) = delete;
    NodeSession& operator=(const NodeSession&) = delete;
    NodeSession(NodeSession&&) = delete;
    NodeSession& operator=(NodeSession&&) = delete;
    /** @brief 初始登记失败可重试；快照捕获资源释放可重入只读查询，不能同步等待本会话 Start/Stop。 */
    using InstanceSnapshotReader = std::function<std::shared_ptr<const std::vector<PluginInstanceAdvertisement>>()>;
    bool Start(InstanceSnapshotReader capture);
    /** @brief 等待初始登记、后台端口、报告和捕获资源释放；不能从本会话端口或清理回调同步调用。 */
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
    std::shared_ptr<memory::MemoryBudget> m_memoryBudget;
    NodeSessionPorts m_ports;
    InstanceSnapshotReader m_instances;
    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    Phase m_phase = Phase::kCreated;
    bool m_stopRequested = false;
    bool m_reportDirty = true;
    std::uint64_t m_reportGeneration = 1;
    // 初始登记在后台启动前完成；启动后仅报告线程访问，Stop 必须 join 后才释放旧快照。
    std::uint64_t m_reportSequence = 0;
    std::shared_ptr<const std::vector<PluginInstanceAdvertisement>> m_lastReport;
    std::string m_controlInstanceId;
    std::thread m_thread;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_NODE_NODE_SESSION_H

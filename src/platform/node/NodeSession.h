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
#include "contracts/PluginContract.h"

namespace dcp {

struct NodeSessionOptions
{
    NodeSessionIdentity session;
    std::uint32_t capacity = 4;
    std::chrono::milliseconds heartbeatInterval{5000};
};

/** @brief 本地直接调用与远端 RPC 各自适配；失败或异常不证明执行退出。
 * 会话串行调用端口，初次登记成功后才心跳或报告；失租后再次登记，不重放业务。
 * 端口可阻塞并抛异常，由会话边界隔离；不能从端口内同步等待本会话停止。
 */
struct NodeSessionPorts
{
    std::function<std::optional<std::string>(const NodeSessionIdentity&, std::uint32_t)> registerNode;
    std::function<bool(const NodeSessionIdentity&)> heartbeat;
    std::function<bool(const NodePluginReport&)> report;
};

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

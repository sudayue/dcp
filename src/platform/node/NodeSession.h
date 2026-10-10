#ifndef DCP_PLATFORM_NODE_NODE_SESSION_H
#define DCP_PLATFORM_NODE_NODE_SESSION_H

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "NodeTypes.h"
#include "platform/node/PluginPublication.h"

namespace dcp {

struct NodeSessionOptions
{
    NodeSessionIdentity session;
    std::uint32_t capacity = 4;
    std::chrono::milliseconds heartbeatInterval{5000};
};

/** @brief 本地直接调用与远端RPC各自适配；失败或异常不证明执行退出。 */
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
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_NODE_NODE_SESSION_H

/** @brief 节点控制 RPC 客户端；拥有端口状态，不维护登记恢复线程。 */
#ifndef DCP_PLATFORM_NODE_NODE_CONTROL_CLIENT_H
#define DCP_PLATFORM_NODE_NODE_CONTROL_CLIENT_H
#include <memory>

#include "NodeControlClientOptions.h"
#include "NodeSession.h"
namespace dcp {
class NodeControlClient final
{
public:
    explicit NodeControlClient(NodeControlClientOptions options);
    ~NodeControlClient();
    /** @brief 返回拥有通信状态的会话端口，可越过客户端对象寿命。
     * 由一个 NodeSession 串行使用，先成功 registerNode 再 heartbeat/report；端口不支持并发登记初始化。
     */
    NodeSessionPorts Ports() const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};
}  // namespace dcp
#endif

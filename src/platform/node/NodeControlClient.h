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
    NodeSessionPorts Ports() const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};
}  // namespace dcp
#endif

/** @brief Worker 注册的锁外探测与票号提交协调 */
#ifndef DCP_PLATFORM_NODE_NODE_REGISTRATION_H
#define DCP_PLATFORM_NODE_NODE_REGISTRATION_H
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "NodeTypes.h"

namespace dcp {
class NodeService;
using NodeProbeFunction = std::function<NodeProbeResult(const std::string&)>;
struct NodeRegistrationRequest
{
    std::string endpoint;
    std::string instanceId;
    std::uint32_t capacity = 0;
};
struct NodeRegistrationResult
{
    bool accepted = false;
    std::string message;
};
class NodeRegistration
{
public:
    NodeRegistration(NodeService& service, NodeProbeFunction probe);
    ~NodeRegistration();
    NodeRegistrationResult Register(const NodeRegistrationRequest& request);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp
#endif

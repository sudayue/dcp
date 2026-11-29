/** @brief 执行节点注册的锁外探测与票号提交协调 */
#ifndef DCP_PLATFORM_NODE_NODE_REGISTRATION_H
#define DCP_PLATFORM_NODE_NODE_REGISTRATION_H
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>

#include <bthread/mutex.h>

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
class NodeRegistration final
{
public:
    NodeRegistration(NodeService& service, NodeProbeFunction probe);
    ~NodeRegistration() = default;
    NodeRegistration(const NodeRegistration&) = delete;
    NodeRegistration& operator=(const NodeRegistration&) = delete;
    NodeRegistrationResult Register(const NodeRegistrationRequest& request);

private:
    using RegistrationTicket = std::uint64_t;
    NodeService& m_nodeService;
    NodeProbeFunction m_probeWorker;
    bthread::Mutex m_registrationMutex;
    RegistrationTicket m_registrationSeq = 0;
    std::unordered_map<std::string, RegistrationTicket> m_latestTicket;
};
}  // namespace dcp
#endif

/** @brief 集成夹具装配正式节点与独立投影，测试不恢复生产对象之间的实现依赖。 */
#ifndef DCP_TEST_SUPPORT_PROJECTED_NODE_SERVICE_H
#define DCP_TEST_SUPPORT_PROJECTED_NODE_SERVICE_H

#include <memory>
#include <utility>

#include "node/NodeService.h"
#include "projection/NodeProjection.h"
#include "projection/RuntimeDb.h"

namespace dcp::test {
class ProjectedNodeService final
{
public:
    ProjectedNodeService(NodeServiceOptions options, RuntimeDb& database)
    {
        options.directoryChangedCallback = [this] {
            if (m_projection) {
                m_projection->Changed();
            }
        };
        m_nodes = std::make_unique<NodeService>(std::move(options));
        m_projection = std::make_unique<NodeProjection>(
            [this] { return RuntimeSnapshot{m_nodes->CaptureSnapshot(), std::nullopt}; }, database
        );
        m_projection->Start();
    }
    ~ProjectedNodeService()
    {
        m_nodes->Stop();
        m_projection.reset();
        m_nodes.reset();
    }
    NodeService& Nodes() const { return *m_nodes; }
    NodeProjection& Projection() const { return *m_projection; }

private:
    std::unique_ptr<NodeService> m_nodes;
    std::unique_ptr<NodeProjection> m_projection;
};
}  // namespace dcp::test
#endif

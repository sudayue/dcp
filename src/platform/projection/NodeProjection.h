/** @brief 非权威运维投影，后台读取完整快照并合并变化、重试写入。 */
#ifndef DCP_PLATFORM_PROJECTION_NODE_PROJECTION_H
#define DCP_PLATFORM_PROJECTION_NODE_PROJECTION_H
#include <chrono>
#include <functional>
#include <memory>
#include <vector>

#include "node/NodeTypes.h"
namespace dcp {
class RuntimeDb;
class NodeProjection final
{
public:
    using SnapshotReader = std::function<std::vector<NodeSnapshot>()>;
    NodeProjection(SnapshotReader capture, RuntimeDb& database);
    ~NodeProjection();
    void Start();
    void Stop();
    void Changed();
    bool Wait(std::chrono::milliseconds timeout) const;
    bool IsAvailable() const;
    bool IsConverged() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp
#endif

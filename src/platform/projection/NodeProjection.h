/** @brief 非权威运维投影，后台读取完整快照并合并变化、重试写入。 */
#ifndef DCP_PLATFORM_PROJECTION_NODE_PROJECTION_H
#define DCP_PLATFORM_PROJECTION_NODE_PROJECTION_H
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "node/NodeTypes.h"
namespace dcp {
class RuntimeDb;
/** @brief 拥有投影线程；调用者串行调用 Start/Stop，数据库和快照读取器借用的资源须覆盖本对象寿命。 */
class NodeProjection final
{
public:
    using SnapshotReader = std::function<std::vector<NodeSnapshot>()>;
    NodeProjection(SnapshotReader capture, RuntimeDb& database);
    ~NodeProjection();
    NodeProjection(const NodeProjection&) = delete;
    NodeProjection& operator=(const NodeProjection&) = delete;
    NodeProjection(NodeProjection&&) = delete;
    NodeProjection& operator=(NodeProjection&&) = delete;

    void Start();
    /** @brief 唤醒并等待投影线程退出；不得在快照读取器内调用。 */
    void Stop();
    void Changed();
    bool Wait(std::chrono::milliseconds timeout) const;
    bool IsAvailable() const;
    bool IsConverged() const;

private:
    void Run();

    SnapshotReader m_capture;
    RuntimeDb& m_database;
    mutable std::mutex m_mutex;
    mutable std::condition_variable m_condition;
    std::thread m_thread;
    bool m_stopping = false;
    bool m_dirty = false;
    bool m_active = false;
};
}  // namespace dcp
#endif

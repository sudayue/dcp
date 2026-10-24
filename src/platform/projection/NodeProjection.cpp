#include "NodeProjection.h"

#include <chrono>
#include <exception>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include "RuntimeDb.h"
#include "infra/log/Log.h"

namespace dcp {
NodeProjection::NodeProjection(SnapshotReader capture, RuntimeDb& database)
    : m_capture(std::move(capture))
    , m_database(database)
{
}
NodeProjection::~NodeProjection()
{
    Stop();
}
void NodeProjection::Start()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_thread.joinable()) {
        return;
    }
    m_stopping = false;
    m_dirty = true;
    m_thread = std::thread([this] { Run(); });
}
void NodeProjection::Stop()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopping = true;
        m_condition.notify_all();
    }
    if (m_thread.joinable()) {
        m_thread.join();
    }
}
void NodeProjection::Changed()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_dirty = true;
    m_condition.notify_all();
}
bool NodeProjection::Wait(std::chrono::milliseconds timeout) const
{
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_condition.wait_for(lock, timeout, [this] { return !m_dirty && !m_active; });
}
bool NodeProjection::IsAvailable() const
{
    return m_database.IsAvailable();
}
bool NodeProjection::IsConverged() const
{
    return Wait(std::chrono::milliseconds::zero());
}

void NodeProjection::Run()
{
    std::optional<RuntimeSnapshot> committed;
    std::unique_lock<std::mutex> lock(m_mutex);
    while (true) {
        m_condition.wait_for(lock, std::chrono::seconds(1), [this] { return m_stopping || m_dirty; });
        if (m_stopping) {
            return;
        }
        m_dirty = false;
        m_active = true;
        lock.unlock();
        bool succeeded = false;
        try {
            auto snapshot = m_capture();
            if (committed && committed.value() == snapshot) {
                succeeded = m_database.RefreshSnapshot();
            } else {
                succeeded = m_database.ReconcileNodes(snapshot.cluster, snapshot.local);
            }
            if (succeeded) {
                committed = std::move(snapshot);
            } else {
                committed.reset();
            }
        } catch (const std::exception& error) {
            committed.reset();
            WARNLOG("Worker 运维对账异常：%s", error.what());
        } catch (...) {
            committed.reset();
            WARNLOG("Worker 运维对账发生未知异常");
        }
        lock.lock();
        m_active = false;
        m_dirty = m_dirty || !succeeded;
        m_condition.notify_all();
        if (!succeeded) {
            // 合并期间的新变化；停止可立即打断重试退避。
            m_condition.wait_for(lock, std::chrono::milliseconds(100), [this] { return m_stopping; });
        }
    }
}
}  // namespace dcp

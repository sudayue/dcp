#include "NodeProjection.h"

#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>

#include "RuntimeDb.h"
#include "infra/log/Log.h"

namespace dcp {
/** @brief 一个合并标记和一个在途快照，SQLite 操作始终位于业务调用线程之外。 */
struct NodeProjection::Impl
{
    Impl(SnapshotReader capture, RuntimeDb& database)
        : m_capture(std::move(capture))
        , m_database(database)
    {
    }
    void Start()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_thread.joinable()) {
            return;
        }
        m_stopping = false;
        m_dirty = true;
        m_thread = std::thread([this] { Run(); });
    }
    void Stop()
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
    ~Impl() { Stop(); }
    void Changed()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_dirty = true;
        m_condition.notify_all();
    }
    bool Wait(std::chrono::milliseconds timeout) const
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_condition.wait_for(lock, timeout, [this] { return !m_dirty && !m_active; });
    }
    void Run()
    {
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
                const auto snapshot = m_capture();
                succeeded = m_database.ReconcileNodes(snapshot);
            } catch (const std::exception& error) {
                WARNLOG("Worker 运维对账异常：%s", error.what());
            } catch (...) {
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
    SnapshotReader m_capture;
    RuntimeDb& m_database;
    mutable std::mutex m_mutex;
    mutable std::condition_variable m_condition;
    std::thread m_thread;
    bool m_stopping = false;
    bool m_dirty = false;
    bool m_active = false;
};

NodeProjection::NodeProjection(SnapshotReader capture, RuntimeDb& database)
    : m_impl(std::make_unique<Impl>(std::move(capture), database))
{
}
NodeProjection::~NodeProjection() = default;
void NodeProjection::Start()
{
    m_impl->Start();
}
void NodeProjection::Stop()
{
    m_impl->Stop();
}
void NodeProjection::Changed()
{
    m_impl->Changed();
}
bool NodeProjection::Wait(std::chrono::milliseconds timeout) const
{
    return m_impl->Wait(timeout);
}
bool NodeProjection::IsAvailable() const
{
    return m_impl->m_database.IsAvailable();
}
bool NodeProjection::IsConverged() const
{
    return Wait(std::chrono::milliseconds::zero());
}
}  // namespace dcp

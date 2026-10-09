/**
 * @file PluginShutdown.h
 * @brief 插件故障或停止的统一截止时间与退出原因
 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_SHUTDOWN_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_SHUTDOWN_H

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>

namespace dcp::plugin {

/** @brief Runtime、宿主与进程退出保障共享首次停止事实，重复请求不延长期限 */
class PluginShutdown
{
public:
    void Request(std::chrono::milliseconds timeout, bool fault = false)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_deadline) {
            m_deadline = std::chrono::steady_clock::now() + timeout;
        }
        m_fault = m_fault || fault;
        m_condition.notify_all();
    }

    bool Faulted() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_fault;
    }

    std::chrono::steady_clock::time_point Deadline() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_deadline.value_or(std::chrono::steady_clock::time_point::max());
    }

    bool WaitForRequest(std::chrono::milliseconds interval)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_condition.wait_for(lock, interval, [this] { return m_deadline.has_value(); });
    }

    /** @brief 仅进程入口使用；返回 true 表示清理未能在统一截止时间内完成 */
    bool WaitForExpiry()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_condition.wait(lock, [this] { return m_completed || m_deadline.has_value(); });
        if (m_completed) {
            return false;
        }
        // 未请求停止时的正常期限仍为无穷；wait 谓词成立后通常已经记录首次停止期限。
        const auto deadline = m_deadline.value_or(std::chrono::steady_clock::time_point::max());
        return !m_condition.wait_until(lock, deadline, [this] { return m_completed; });
    }

    /** @brief 进程入口在宿主及其资源清理完毕后解除退出保障 */
    void Complete()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_completed = true;
        m_condition.notify_all();
    }

private:
    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    std::optional<std::chrono::steady_clock::time_point> m_deadline;
    bool m_fault = false;
    bool m_completed = false;
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_SHUTDOWN_H

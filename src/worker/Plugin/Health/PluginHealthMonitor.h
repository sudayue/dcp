/**
 * @file PluginHealthMonitor.h
 * @brief Plugin 健康探测循环与状态反馈
 */

#ifndef DCP_WORKER_PLUGIN_HEALTH_PLUGIN_HEALTH_MONITOR_H
#define DCP_WORKER_PLUGIN_HEALTH_PLUGIN_HEALTH_MONITOR_H

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <bthread/types.h>

#include "Plugin/Client/PluginClient.h"
#include "Plugin/Directory/PluginDirectory.h"

namespace dcp {

struct PluginHealthMonitorOptions
{
    using ThreadRoutine = void* (*)(void*);
    using ThreadStarter = std::function<int(bthread_t*, ThreadRoutine, void*)>;

    std::chrono::milliseconds probeInterval{30000};  ///< 完整健康探测周期
    std::chrono::milliseconds rpcTimeout{1000};      ///< 单次 HealthCheck deadline
    std::size_t maxConcurrency = 4;                  ///< 固定并发窗口
    std::uint32_t failureThreshold = 2;              ///< 连续失败驱逐阈值
    ThreadStarter threadStarter;                     ///< 后台线程创建边界；空值使用 bthread 默认实现
};

/**
 * @class PluginHealthMonitor
 * @brief 独占健康线程循环并将探测结果反馈给实时 Directory
 */
class PluginHealthMonitor
{
public:
    /** @brief 创建健康监控模块 */
    PluginHealthMonitor(PluginDirectory& directory, PluginClient& client, PluginHealthMonitorOptions options = {});
    /** @brief 停止后台循环 */
    ~PluginHealthMonitor();

    PluginHealthMonitor(const PluginHealthMonitor&) = delete;
    PluginHealthMonitor& operator=(const PluginHealthMonitor&) = delete;

    /** @brief 幂等启动健康循环 */
    bool Start();
    /** @brief 幂等停止、唤醒并等待健康循环退出 */
    void Stop();
    /** @brief 同步执行一次租约维护和完整健康探测 */
    void ProbeOnce();

private:
    struct ProbeContext
    {
        PluginHealthMonitor* monitor = nullptr;
        PluginRoute route;
    };

    static void* MonitorRoutine(void* argument);
    static void* ProbeRoutine(void* argument);
    void Run();
    void ProbeOnceImpl(bool stopAware);
    void ProbeRoute(const PluginRoute& route);

    PluginDirectory& m_directory;
    PluginClient& m_client;
    PluginHealthMonitorOptions m_options;
    std::atomic<bool> m_running{false};
    bool m_started = false;
    bthread_t m_bthread{};
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_HEALTH_PLUGIN_HEALTH_MONITOR_H

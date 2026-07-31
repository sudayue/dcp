/**
 * @file PluginHealthMonitor.cpp
 * @brief PluginHealthMonitor 实现
 */

#include "PluginHealthMonitor.h"

#include <algorithm>
#include <cerrno>
#include <vector>

#include <bthread/bthread.h>

#include "Log/Log.h"

namespace dcp {
namespace {

constexpr std::int64_t kLeaseCleanupIntervalUs = 1000 * 1000LL;

}  // namespace

PluginHealthMonitor::PluginHealthMonitor(PluginDirectory& directory, PluginClient& client,
                                         PluginHealthMonitorOptions options)
    : m_directory(directory), m_client(client), m_options(std::move(options))
{
    m_options.probeInterval = std::max(std::chrono::milliseconds(1), m_options.probeInterval);
    m_options.rpcTimeout = std::max(std::chrono::milliseconds(1), m_options.rpcTimeout);
    m_options.maxConcurrency = std::max<std::size_t>(1, m_options.maxConcurrency);
    m_options.failureThreshold = std::max<std::uint32_t>(1, m_options.failureThreshold);
    if (!m_options.threadStarter) {
        m_options.threadStarter = [](bthread_t* thread, PluginHealthMonitorOptions::ThreadRoutine routine,
                                     void* argument) {
            return bthread_start_background(thread, nullptr, routine, argument);
        };
    }
}

PluginHealthMonitor::~PluginHealthMonitor()
{
    Stop();
}

bool PluginHealthMonitor::Start()
{
    bool expected = false;
    if (!m_running.compare_exchange_strong(expected, true)) {
        return true;
    }
    if (m_options.threadStarter(&m_bthread, &PluginHealthMonitor::MonitorRoutine, this) != 0) {
        m_running.store(false);
        return false;
    }
    m_started = true;
    return true;
}

void PluginHealthMonitor::Stop()
{
    {
        std::lock_guard<bthread::Mutex> lock(m_waitMutex);
        m_running.store(false, std::memory_order_release);
    }
    m_waitCondition.notify_all();
    if (m_started) {
        bthread_join(m_bthread, nullptr);
        m_started = false;
    }
}

void PluginHealthMonitor::ProbeOnce()
{
    m_directory.RemoveExpired();
    ProbeOnceImpl(false);
}

void* PluginHealthMonitor::MonitorRoutine(void* argument)
{
    static_cast<PluginHealthMonitor*>(argument)->Run();
    return nullptr;
}

void* PluginHealthMonitor::ProbeRoutine(void* argument)
{
    auto* context = static_cast<ProbeContext*>(argument);
    context->monitor->ProbeRoute(context->route);
    return nullptr;
}

void PluginHealthMonitor::Run()
{
    auto nextProbeAt = std::chrono::steady_clock::now();
    while (m_running.load(std::memory_order_acquire)) {
        m_directory.RemoveExpired();
        const auto now = std::chrono::steady_clock::now();
        if (now >= nextProbeAt) {
            ProbeOnceImpl(true);
            nextProbeAt = std::chrono::steady_clock::now() + m_options.probeInterval;
        }
        const auto waitDuration =
            std::min(std::chrono::microseconds(kLeaseCleanupIntervalUs),
                     std::max(std::chrono::microseconds(1), std::chrono::duration_cast<std::chrono::microseconds>(
                                                                nextProbeAt - std::chrono::steady_clock::now())));
        std::unique_lock<bthread::Mutex> waitLock(m_waitMutex);
        while (m_running.load(std::memory_order_acquire)) {
            if (m_waitCondition.wait_for(waitLock, waitDuration.count()) == ETIMEDOUT) {
                break;
            }
        }
        if (!m_running.load(std::memory_order_acquire)) {
            break;
        }
        waitLock.unlock();
    }
}

void PluginHealthMonitor::ProbeOnceImpl(bool stopAware)
{
    const std::vector<PluginRoute> routes = m_directory.ListAll();
    for (std::size_t windowStart = 0; windowStart < routes.size(); windowStart += m_options.maxConcurrency) {
        if (stopAware && !m_running.load(std::memory_order_acquire)) {
            break;
        }
        const std::size_t windowEnd = std::min(routes.size(), windowStart + m_options.maxConcurrency);
        std::vector<ProbeContext> contexts(windowEnd - windowStart);
        std::vector<bthread_t> bthreads(windowEnd - windowStart);
        std::vector<bool> started(windowEnd - windowStart, false);
        for (std::size_t index = windowStart; index < windowEnd; ++index) {
            const std::size_t contextIndex = index - windowStart;
            contexts[contextIndex] = {this, routes[index]};
            if (bthread_start_background(&bthreads[contextIndex], nullptr, &PluginHealthMonitor::ProbeRoutine,
                                         &contexts[contextIndex]) == 0) {
                started[contextIndex] = true;
            } else {
                ProbeRoute(routes[index]);
            }
        }
        for (std::size_t index = 0; index < started.size(); ++index) {
            if (started[index]) {
                bthread_join(bthreads[index], nullptr);
            }
        }
    }
}

void PluginHealthMonitor::ProbeRoute(const PluginRoute& route)
{
    dcp::plugin::v1::PluginHealthCheckResponse response;
    const PluginRpcResult result = m_client.HealthCheck(route, m_options.rpcTimeout, &response);
    if (result.succeeded && response.status().code() == dcp::v1::OPERATION_CODE_OK) {
        m_directory.RecordHealthSuccess(route.Snapshot());
        return;
    }
    const auto removedRoute = m_directory.RecordHealthFailure(route.Snapshot(), m_options.failureThreshold);
    if (removedRoute.has_value()) {
        WARNLOG("Plugin 健康探测失败并驱逐: route_key=%s instance_id=%s", route.routeKey.c_str(),
                route.instanceId.c_str());
    }
}

}  // namespace dcp

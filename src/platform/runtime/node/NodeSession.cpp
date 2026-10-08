#include "NodeSession.h"

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "runtime/execution/PluginService.h"

namespace dcp {
struct NodeSession::Impl
{
    enum class Phase
    {
        kCreated,
        kStarting,
        kRunning,
        kStopping,
        kStopped,
    };

    Impl(NodeSessionOptions value, NodeSessionPorts callbacks)
        : options(std::move(value))
        , ports(std::move(callbacks))
    {
        if (options.session.endpoint.empty() || !IsValidUuid(options.session.instanceId) || options.capacity == 0 ||
            options.heartbeatInterval.count() <= 0 || !ports.registerNode || !ports.heartbeat || !ports.report) {
            throw std::invalid_argument("节点会话身份、容量、心跳或端口非法");
        }
    }

    bool RecoverRegistration()
    {
        const auto control = ports.registerNode(options.session, options.capacity);
        if (!control || !IsValidUuid(*control)) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex);
        controlInstanceId = *control;
        reportDirty = true;
        ++reportGeneration;
        lastReport.reset();
        return true;
    }

    bool Start(PluginService& service)
    {
        {
            std::unique_lock<std::mutex> lock(mutex);
            condition.wait(lock, [this] { return phase != Phase::kStarting; });
            if (phase != Phase::kCreated) {
                return phase == Phase::kRunning;
            }
            phase = Phase::kStarting;
            stopRequested = false;
            plugins = &service;
        }
        bool registered = false;
        try {
            registered = RecoverRegistration();
        } catch (...) {
            ERRLOG("节点初始登记异常，回滚会话启动");
        }
        std::lock_guard<std::mutex> lock(mutex);
        if (registered && !stopRequested) {
            try {
                phase = Phase::kRunning;
                thread = std::thread([this] { Run(); });
                condition.notify_all();
                return true;
            } catch (...) {
                ERRLOG("节点会话报告线程启动失败");
            }
        }
        plugins = nullptr;
        phase = stopRequested ? Phase::kStopped : Phase::kCreated;
        condition.notify_all();
        return false;
    }

    void Stop()
    {
        {
            std::unique_lock<std::mutex> lock(mutex);
            if (phase == Phase::kStarting) {
                stopRequested = true;
                condition.wait(lock, [this] { return phase != Phase::kStarting; });
            }
            if (phase == Phase::kCreated) {
                phase = Phase::kStopped;
            }
            if (phase == Phase::kStopped) {
                return;
            }
            if (phase == Phase::kStopping) {
                condition.wait(lock, [this] { return phase == Phase::kStopped; });
                return;
            }
            phase = Phase::kStopping;
            condition.notify_all();
        }
        if (thread.joinable()) {
            thread.join();
        }
        std::lock_guard<std::mutex> lock(mutex);
        plugins = nullptr;
        phase = Phase::kStopped;
        condition.notify_all();
    }

    bool ReportPlugins()
    {
        std::uint64_t generation;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!reportDirty) {
                return true;
            }
            generation = reportGeneration;
        }
        WorkerPluginReport report;
        report.session = options.session;
        for (auto& instance : plugins->CaptureProjection().plugins) {
            report.instances.push_back(
                {instance.instanceId, instance.rpcEndpoint, instance.instanceName,
                 MakePluginAdvertisement(std::move(instance.descriptor), instance.policy)}
            );
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            const bool unchanged =
                lastReport && report.instances.size() == lastReport->size() &&
                std::equal(
                    report.instances.begin(), report.instances.end(), lastReport->begin(),
                    [](const auto& left, const auto& right) {
                        return left.instanceId == right.instanceId && left.rpcEndpoint == right.rpcEndpoint &&
                               left.instanceName == right.instanceName && left.advertisement == right.advertisement;
                    }
                );
            if (unchanged) {
                if (generation == reportGeneration) {
                    reportDirty = false;
                }
                return true;
            }
            report.reportSequence = ++reportSequence;
        }
        if (!ports.report(report)) {
            // 报告拒绝可能表示登记已丢失；立即恢复控制会话，原报告仍按退避重试。
            RecoverRegistration();
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex);
        lastReport = std::move(report.instances);
        if (generation == reportGeneration) {
            reportDirty = false;
        }
        return true;
    }

    void Run() noexcept
    {
        auto backoff = options.heartbeatInterval;
        const auto maxBackoff = backoff * 8;
        auto heartbeatDeadline = std::chrono::steady_clock::now();
        while (true) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (phase != Phase::kRunning) {
                    return;
                }
            }
            bool succeeded = false;
            try {
                succeeded = true;
                if (std::chrono::steady_clock::now() >= heartbeatDeadline) {
                    succeeded = ports.heartbeat(options.session) || RecoverRegistration();
                    if (succeeded) {
                        heartbeatDeadline = std::chrono::steady_clock::now() + options.heartbeatInterval;
                    }
                }
                succeeded = succeeded && ReportPlugins();
            } catch (...) {
                succeeded = false;
                WARNLOG("节点控制端口异常，保留报告并退避恢复");
            }
            std::unique_lock<std::mutex> lock(mutex);
            if (succeeded) {
                backoff = options.heartbeatInterval;
                condition.wait_until(lock, heartbeatDeadline, [this] {
                    return phase != Phase::kRunning || reportDirty;
                });
            } else {
                // dirty通知不能跳过失败退避，Stop仍可及时唤醒。
                condition.wait_for(lock, backoff, [this] { return phase != Phase::kRunning; });
                backoff = std::min(backoff * 2, maxBackoff);
            }
        }
    }

    NodeSessionOptions options;
    NodeSessionPorts ports;
    PluginService* plugins = nullptr;
    mutable std::mutex mutex;
    std::condition_variable condition;
    Phase phase = Phase::kCreated;
    bool stopRequested = false;
    bool reportDirty = true;
    std::uint64_t reportGeneration = 1;
    std::uint64_t reportSequence = 0;
    std::optional<std::vector<PluginInstanceAdvertisement>> lastReport;
    std::string controlInstanceId;
    std::thread thread;
};

NodeSession::NodeSession(NodeSessionOptions options, NodeSessionPorts ports)
    : m_impl(std::make_unique<Impl>(std::move(options), std::move(ports)))
{
}
NodeSession::~NodeSession()
{
    Stop();
}
bool NodeSession::Start(PluginService& plugins)
{
    return m_impl->Start(plugins);
}
void NodeSession::Stop()
{
    m_impl->Stop();
}
void NodeSession::NotifyPluginsChanged()
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->phase == Impl::Phase::kStarting || m_impl->phase == Impl::Phase::kRunning) {
        m_impl->reportDirty = true;
        ++m_impl->reportGeneration;
        m_impl->condition.notify_all();
    }
}
const std::string& NodeSession::InstanceId() const noexcept
{
    return m_impl->options.session.instanceId;
}
std::string NodeSession::ControlInstanceId() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->phase != Impl::Phase::kStarting && m_impl->phase != Impl::Phase::kRunning) {
        return {};
    }
    return m_impl->controlInstanceId;
}
}  // namespace dcp

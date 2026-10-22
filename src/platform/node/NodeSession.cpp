
#include "NodeSession.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "contracts/PluginMemory.h"
#include "contracts/PluginRegistration.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"

namespace dcp {
NodeSession::NodeSession(
    NodeSessionOptions options, NodeSessionPorts ports, std::shared_ptr<memory::MemoryBudget> memoryBudget
)
    : m_options(std::move(options))
    , m_memoryBudget(std::move(memoryBudget))
    , m_ports(std::move(ports))
{
    if (m_options.session.endpoint.empty() || !IsValidUuid(m_options.session.instanceId) || m_options.capacity == 0 ||
        m_options.heartbeatInterval.count() <= 0 || !m_ports.registerNode || !m_ports.heartbeat || !m_ports.report) {
        throw std::invalid_argument("节点会话身份、容量、心跳或端口非法");
    }
}

NodeSession::~NodeSession()
{
    Stop();
}

bool NodeSession::Start(InstanceSnapshotReader capture)
{
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_condition.wait(lock, [this] { return m_phase != Phase::kStarting; });
        if (m_phase != Phase::kCreated) {
            return m_phase == Phase::kRunning;
        }
        if (!capture) {
            throw std::invalid_argument("节点会话缺少实例快照端口");
        }
        m_phase = Phase::kStarting;
        m_stopRequested = false;
        m_instances = std::move(capture);
    }
    bool registered = false;
    try {
        registered = RecoverRegistration();
    } catch (...) {
        ERRLOG("节点初始登记异常，回滚会话启动");
    }
    InstanceSnapshotReader retired;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (registered && !m_stopRequested) {
            try {
                m_phase = Phase::kRunning;
                m_thread = std::thread([this] { Run(); });
                m_condition.notify_all();
                return true;
            } catch (...) {
                m_phase = Phase::kStarting;
                ERRLOG("节点会话报告线程启动失败");
            }
        }
        retired = std::move(m_instances);
        m_controlInstanceId.clear();
    }
    m_lastReport.reset();
    retired = {};
    // 回调捕获的最后一个资源可能重入查询；清理完成前仍由本次 Start 拥有完成权。
    std::lock_guard<std::mutex> lock(m_mutex);
    m_phase = m_stopRequested ? Phase::kStopped : Phase::kCreated;
    m_condition.notify_all();
    return false;
}

void NodeSession::Stop()
{
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_phase == Phase::kStarting) {
            m_stopRequested = true;
            m_condition.wait(lock, [this] { return m_phase != Phase::kStarting; });
        }
        if (m_phase == Phase::kCreated) {
            m_phase = Phase::kStopped;
        }
        if (m_phase == Phase::kStopped) {
            return;
        }
        if (m_phase == Phase::kStopping) {
            m_condition.wait(lock, [this] { return m_phase == Phase::kStopped; });
            return;
        }
        m_phase = Phase::kStopping;
        m_condition.notify_all();
    }
    if (m_thread.joinable()) {
        m_thread.join();
    }
    InstanceSnapshotReader retired;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        retired = std::move(m_instances);
        m_controlInstanceId.clear();
    }
    m_lastReport.reset();
    retired = {};
    // 其他 Stop 继续等待 kStopping，不能越过共享快照与捕获资源的实际释放尾部。
    std::lock_guard<std::mutex> lock(m_mutex);
    m_phase = Phase::kStopped;
    m_condition.notify_all();
}

void NodeSession::NotifyPluginsChanged()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_phase == Phase::kStarting || m_phase == Phase::kRunning) {
        m_reportDirty = true;
        ++m_reportGeneration;
        m_condition.notify_all();
    }
}

const std::string& NodeSession::InstanceId() const noexcept
{
    return m_options.session.instanceId;
}

std::string NodeSession::ControlInstanceId() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_phase != Phase::kStarting && m_phase != Phase::kRunning) {
        return {};
    }
    return m_controlInstanceId;
}

bool NodeSession::RecoverRegistration()
{
    const auto control = m_ports.registerNode(m_options.session, m_options.capacity);
    if (!control || !IsValidUuid(*control)) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_controlInstanceId = *control;
        m_reportDirty = true;
        ++m_reportGeneration;
    }
    m_lastReport.reset();
    return true;
}

bool NodeSession::ReportPlugins()
{
    std::uint64_t generation;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_reportDirty) {
            return true;
        }
        generation = m_reportGeneration;
    }
    const auto instances = m_instances();
    if (!instances) {
        return false;
    }
    if (m_lastReport && *instances == *m_lastReport) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (generation == m_reportGeneration) {
            m_reportDirty = false;
        }
        return true;
    }
    memory::MemoryLease held;
    if (m_memoryBudget) {
        const auto bytes = PluginInstancesMemoryBytes(*instances);
        auto acquired = m_memoryBudget->TryAcquire(bytes);
        if (!acquired) {
            return false;
        }
        held = std::move(*acquired);
    }
    NodePluginReport report;
    report.session = m_options.session;
    report.instances = *instances;
    report.reportSequence = ++m_reportSequence;
    if (!m_ports.report(report)) {
        // 报告拒绝可能表示登记已丢失；立即恢复控制会话，原报告仍按退避重试。
        RecoverRegistration();
        return false;
    }
    m_lastReport = instances;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (generation == m_reportGeneration) {
        m_reportDirty = false;
    }
    return true;
}

void NodeSession::Run() noexcept
{
    auto backoff = m_options.heartbeatInterval;
    const auto maxBackoff = backoff * 8;
    auto heartbeatDeadline = std::chrono::steady_clock::now();
    while (true) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_phase != Phase::kRunning) {
                return;
            }
        }
        bool succeeded = true;
        try {
            if (std::chrono::steady_clock::now() >= heartbeatDeadline) {
                succeeded = m_ports.heartbeat(m_options.session) || RecoverRegistration();
                if (succeeded) {
                    heartbeatDeadline = std::chrono::steady_clock::now() + m_options.heartbeatInterval;
                }
            }
            succeeded = succeeded && ReportPlugins();
        } catch (...) {
            succeeded = false;
            WARNLOG("节点控制端口异常，保留报告并退避恢复");
        }
        std::unique_lock<std::mutex> lock(m_mutex);
        if (succeeded) {
            backoff = m_options.heartbeatInterval;
            m_condition.wait_until(lock, heartbeatDeadline, [this] {
                return m_phase != Phase::kRunning || m_reportDirty;
            });
        } else {
            // dirty通知不能跳过失败退避，Stop仍可及时唤醒。
            m_condition.wait_for(lock, backoff, [this] { return m_phase != Phase::kRunning; });
            backoff = std::min(backoff * 2, maxBackoff);
        }
    }
}

}  // namespace dcp

#include "WorkerRegistration.h"

#include <exception>
#include <mutex>
#include <unordered_map>
#include <utility>

#include <bthread/mutex.h>

#include "WorkerService.h"

namespace dcp {
struct WorkerRegistration::Impl
{
    Impl(WorkerService& service, WorkerProbeFunction probe)
        : m_workerService(service)
        , m_probeWorker(std::move(probe))
    {
    }
    WorkerRegistrationResult Register(const WorkerRegistrationRequest& request);
    using RegistrationTicket = std::uint64_t;
    WorkerService& m_workerService;
    WorkerProbeFunction m_probeWorker;
    bthread::Mutex m_registrationMutex;
    RegistrationTicket m_registrationSeq = 0;
    std::unordered_map<std::string, RegistrationTicket> m_latestTicket;
};
WorkerRegistrationResult WorkerRegistration::Impl::Register(const WorkerRegistrationRequest& request)
{
    WorkerRegistrationResult result;
    if (!m_probeWorker || request.endpoint.empty() || request.instanceId.empty() || request.capacity == 0) {
        return {false, "Worker 注册参数无效"};
    }
    RegistrationTicket ticket = 0;
    {
        std::lock_guard<bthread::Mutex> registrationLock(m_registrationMutex);
        ticket = ++m_registrationSeq;
        m_latestTicket[request.endpoint] = ticket;
    }
    const auto discardTicket = [this, &request, ticket]() {
        std::lock_guard<bthread::Mutex> registrationLock(m_registrationMutex);
        const auto ticketIterator = m_latestTicket.find(request.endpoint);
        if (ticketIterator != m_latestTicket.end() && ticketIterator->second == ticket) {
            m_latestTicket.erase(ticketIterator);
        }
    };

    // Probe 必须在锁外执行，避免一个慢 Worker 阻塞其他 endpoint 的注册。
    WorkerProbeResult probeResult;
    try {
        probeResult = m_probeWorker(request.endpoint);
    } catch (const std::exception& error) {
        result.accepted = false;
        result.message = "Worker Probe 异常：" + std::string(error.what());
        discardTicket();
        return result;
    } catch (...) {
        result.accepted = false;
        result.message = "Worker Probe 发生未知异常";
        discardTicket();
        return result;
    }
    if (!probeResult.succeeded) {
        result.accepted = false;
        result.message = probeResult.message.empty() ? "Worker Probe 失败" : probeResult.message;
        discardTicket();
        return result;
    }
    if (probeResult.instanceId != request.instanceId || probeResult.capacity != request.capacity) {
        result.accepted = false;
        result.message = "Worker Probe 身份或 capacity 不匹配";
        discardTicket();
        return result;
    }

    WorkerRegistrationChange change;
    {
        std::lock_guard<bthread::Mutex> registrationLock(m_registrationMutex);
        const auto ticketIterator = m_latestTicket.find(request.endpoint);
        if (ticketIterator == m_latestTicket.end() || ticketIterator->second != ticket) {
            return {false, "Worker 注册已被更新实例取代"};
        }
        change = m_workerService.CommitRegistration(request.endpoint, request.instanceId, request.capacity);
        m_latestTicket.erase(ticketIterator);
    }
    // 顺序投影与会话移除回调都在票号锁外；过时投影由单调 sequence 拒绝。
    m_workerService.PublishRegistration(change);
    result.accepted = change.result.accepted;
    result.message = change.result.accepted ? "Worker 登记成功" : "Worker 实例登记失败";
    return result;
}

WorkerRegistration::WorkerRegistration(WorkerService& service, WorkerProbeFunction probe)
    : m_impl(std::make_unique<Impl>(service, std::move(probe)))
{
}

WorkerRegistration::~WorkerRegistration() = default;
WorkerRegistrationResult WorkerRegistration::Register(const WorkerRegistrationRequest& request)
{
    return m_impl->Register(request);
}
}  // namespace dcp

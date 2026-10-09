
#include "PluginRegistration.h"

#include <mutex>
#include <unordered_map>
#include <utility>

#include <bthread/mutex.h>

#include "PluginService.h"

namespace dcp {
struct PluginRegistration::Impl
{
    Impl(PluginService& service, PluginProbeFunction probe)
        : m_pluginService(service)
        , m_probe(std::move(probe))
    {
    }
    PluginRegistrationResult Register(const node_execution::RegisterPluginCommand& command);
    using RegistrationTicket = std::uint64_t;
    PluginService& m_pluginService;
    PluginProbeFunction m_probe;
    bthread::Mutex m_registrationMutex;
    RegistrationTicket m_registrationSeq = 0;
    std::unordered_map<std::string, RegistrationTicket> m_latestTicket;
};
PluginRegistrationResult PluginRegistration::Impl::Register(const node_execution::RegisterPluginCommand& command)
{
    PluginRegistrationResult result;
    RegistrationTicket ticket = 0;
    {
        std::lock_guard<bthread::Mutex> registrationLock(m_registrationMutex);
        ticket = ++m_registrationSeq;
        m_latestTicket[command.rpcEndpoint] = ticket;
    }
    const auto discardTicket = [this, &command, ticket]() {
        std::lock_guard<bthread::Mutex> registrationLock(m_registrationMutex);
        const auto ticketIterator = m_latestTicket.find(command.rpcEndpoint);
        if (ticketIterator != m_latestTicket.end() && ticketIterator->second == ticket) {
            m_latestTicket.erase(ticketIterator);
        }
    };

    // Probe 必须在锁外执行；期间新注册会给同一 endpoint 颁发更新 ticket。
    PluginProbeResult probeResult;
    try {
        probeResult = m_probe(command.rpcEndpoint);
    } catch (...) {
        discardTicket();
        return {false, "插件探测发生异常"};
    }
    if (!probeResult.transportSucceeded || !probeResult.message.empty()) {
        result.accepted = false;
        result.message = probeResult.message.empty() ? "Probe 失败" : probeResult.message;
        discardTicket();
        return result;
    }
    const bool matches = MakePluginAdvertisement(probeResult.descriptor, probeResult.policy) ==
                             MakePluginAdvertisement(command.descriptor, command.policy) &&
                         probeResult.instanceName == command.instanceName;
    if (probeResult.instanceId != command.instanceId || !matches) {
        result.accepted = false;
        result.message = "Probe 返回身份与注册请求不一致";
        discardTicket();
        return result;
    }

    RegisterResult registration;
    {
        std::lock_guard<bthread::Mutex> registrationLock(m_registrationMutex);
        const auto ticketIterator = m_latestTicket.find(command.rpcEndpoint);
        if (ticketIterator == m_latestTicket.end() || ticketIterator->second != ticket) {
            result.accepted = false;
            result.message = "注册请求已被更新的注册取代（stale/no-op）";
            return result;
        }
        registration = m_pluginService.CommitVerified(command);
        m_latestTicket.erase(ticketIterator);
        result.accepted = registration.IsSuccess();
        result.message = registration.message;
    }
    // 目录提交与票号检查原子完成；移除和目录变更通知不能在注册锁内执行。
    m_pluginService.PublishRegistration(registration);
    return result;
}

PluginRegistration::PluginRegistration(PluginService& service, PluginProbeFunction probe)
    : m_impl(std::make_unique<Impl>(service, std::move(probe)))
{
}

PluginRegistration::~PluginRegistration() = default;
PluginRegistrationResult PluginRegistration::Register(const node_execution::RegisterPluginCommand& command)
{
    return m_impl->Register(command);
}
}  // namespace dcp

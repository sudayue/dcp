/**
 * @file RegistrationSession.cpp
 * @brief Plugin 主动注册与续租会话实现
 */

#include "plugins/Core/RegistrationSession.h"

#include <algorithm>
#include <random>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "Log/Log.h"
#include "plugins/Core/PluginRegistrationClientV2.h"

namespace dcp {

namespace {

constexpr int kPluginRegistrationRpcTimeoutMs = 3000;
constexpr int kRegistrationMaxBackoffMs = 30000;
constexpr int kDefaultPluginLeaseTtlMs = 30000;
constexpr char kBrpcProtocol[] = "baidu_std";

bool InitRegistryChannel(const std::string& workerEndpoint, brpc::Channel* channel)
{
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = kPluginRegistrationRpcTimeoutMs;
    options.timeout_ms = kPluginRegistrationRpcTimeoutMs;
    options.max_retry = 0;
    return channel->Init(workerEndpoint.c_str(), &options) == 0;
}

}  // namespace

RegistrationSession::RegistrationSession(RegistrationSessionOptions options)
    : m_options(std::move(options)),
      m_leaseTtl(m_options.fallbackLeaseTtl.count() > 0 ? m_options.fallbackLeaseTtl
                                                        : std::chrono::milliseconds(kDefaultPluginLeaseTtlMs))
{
}

RegistrationSession::~RegistrationSession()
{
    Stop();
}

bool RegistrationSession::Start()
{
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_condition.wait(lock, [this]() { return m_state != State::kStopping; });
        if (m_state == State::kRunning) {
            return m_registered;
        }
        if (m_state == State::kStarting) {
            m_condition.wait(lock, [this]() { return m_state != State::kStarting; });
            return m_state == State::kRunning && m_registered;
        }
        m_state = State::kStarting;
    }

    const bool initiallyRegistered = RegisterOnce();
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_state == State::kStopping) {
            lock.unlock();
            UnregisterOnce();
            lock.lock();
            m_state = State::kStopped;
            m_condition.notify_all();
            return false;
        }
        try {
            m_thread = std::thread(&RegistrationSession::Run, this);
        } catch (...) {
            lock.unlock();
            UnregisterOnce();
            lock.lock();
            m_state = State::kStopped;
            m_condition.notify_all();
            return false;
        }
        m_state = State::kRunning;
        m_condition.notify_all();
    }
    return initiallyRegistered;
}

void RegistrationSession::Stop()
{
    std::thread thread;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_state == State::kStopped) {
            return;
        }
        if (m_state == State::kStopping) {
            m_condition.wait(lock, [this]() { return m_state == State::kStopped; });
            return;
        }
        if (m_state == State::kStarting) {
            m_state = State::kStopping;
            m_condition.notify_all();
            m_condition.wait(lock, [this]() { return m_state == State::kStopped; });
            return;
        }
        m_state = State::kStopping;
        thread = std::move(m_thread);
    }
    m_condition.notify_all();
    if (thread.joinable()) {
        thread.join();
    }
}

bool RegistrationSession::IsRegistered() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_registered;
}

void RegistrationSession::Run()
{
    int retryBackoffMs = static_cast<int>(m_options.initialRetryBackoff.count());
    while (!IsStopping()) {
        if (IsRegistered()) {
            if (WaitFor(GetRenewInterval())) {
                break;
            }
            if (!RenewOnce()) {
                MarkLeaseInvalid();
            }
            retryBackoffMs = static_cast<int>(m_options.initialRetryBackoff.count());
            continue;
        }

        if (RegisterOnce()) {
            retryBackoffMs = static_cast<int>(m_options.initialRetryBackoff.count());
            continue;
        }
        if (WaitFor(std::chrono::milliseconds(retryBackoffMs))) {
            break;
        }
        retryBackoffMs = std::min(retryBackoffMs * 2, kRegistrationMaxBackoffMs);
    }
    UnregisterOnce();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state = State::kStopped;
    }
    m_condition.notify_all();
}

bool RegistrationSession::RegisterOnce()
{
    brpc::Channel channel;
    if (!InitRegistryChannel(m_options.workerEndpoint, &channel)) {
        return false;
    }

    dcp::worker::v1::PluginRegistryService_Stub stub(&channel);
    dcp::worker::v1::RegisterPluginResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(kPluginRegistrationRpcTimeoutMs);
    stub.RegisterPlugin(&controller, &m_options.registrationRequest, &response, nullptr);
    if (controller.Failed() || response.status().code() != dcp::v1::OPERATION_CODE_OK) {
        return false;
    }
    if (!RegisterV2Once()) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_leaseTtl =
        response.lease_ttl_ms() > 0 ? std::chrono::milliseconds(response.lease_ttl_ms()) : m_options.fallbackLeaseTtl;
    m_registered = true;
    INFOLOG("Plugin 注册会话已建立: instance_id=%s", m_options.registrationRequest.instance_id().c_str());
    return true;
}

bool RegistrationSession::RenewOnce()
{
    if (m_options.plugin.has_value()) {
        return HeartbeatV2Once();
    }
    brpc::Channel channel;
    if (!InitRegistryChannel(m_options.workerEndpoint, &channel)) {
        return false;
    }
    dcp::worker::v1::PluginRegistryService_Stub stub(&channel);
    dcp::worker::v1::RenewLeaseRequest request;
    request.set_instance_id(m_options.registrationRequest.instance_id());
    dcp::worker::v1::RenewLeaseResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(kPluginRegistrationRpcTimeoutMs);
    stub.RenewLease(&controller, &request, &response, nullptr);
    if (controller.Failed() || response.status().code() != dcp::v1::OPERATION_CODE_OK) {
        return false;
    }
    if (response.lease_ttl_ms() > 0) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_leaseTtl = std::chrono::milliseconds(response.lease_ttl_ms());
    }
    return true;
}

bool RegistrationSession::RegisterV2Once()
{
    if (!m_options.plugin.has_value()) {
        return true;
    }
    PluginRegistrationClientV2 client({m_options.workerEndpoint, kPluginRegistrationRpcTimeoutMs});
    const auto result =
        client.RegisterPlugin(*m_options.plugin, m_options.pluginEndpoint, m_options.registrationRequest.instance_id());
    if (!result.transportSucceeded || !result.success) {
        WARNLOG("Plugin v2 注册失败: instance_id=%s error=%s", m_options.registrationRequest.instance_id().c_str(),
                result.message.c_str());
        return false;
    }
    return true;
}

bool RegistrationSession::HeartbeatV2Once()
{
    if (!m_options.plugin.has_value()) {
        return true;
    }
    PluginRegistrationClientV2 client({m_options.workerEndpoint, kPluginRegistrationRpcTimeoutMs});
    const auto result = client.PluginHeartbeat(m_options.pluginEndpoint, m_options.registrationRequest.instance_id());
    return result.transportSucceeded && result.registered;
}

void RegistrationSession::UnregisterOnce()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_registered) {
            return;
        }
    }

    if (m_options.plugin.has_value()) {
        MarkLeaseInvalid();
        return;
    }

    brpc::Channel channel;
    if (!InitRegistryChannel(m_options.workerEndpoint, &channel)) {
        MarkLeaseInvalid();
        return;
    }
    dcp::worker::v1::PluginRegistryService_Stub stub(&channel);
    dcp::worker::v1::UnregisterPluginRequest request;
    request.set_instance_id(m_options.registrationRequest.instance_id());
    dcp::worker::v1::UnregisterPluginResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(kPluginRegistrationRpcTimeoutMs);
    stub.UnregisterPlugin(&controller, &request, &response, nullptr);
    MarkLeaseInvalid();
}

bool RegistrationSession::WaitFor(std::chrono::milliseconds duration)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_condition.wait_for(lock, duration, [this]() { return m_state == State::kStopping; });
}

std::chrono::milliseconds RegistrationSession::GetRenewInterval() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto baseInterval = std::max(std::chrono::milliseconds(1), m_leaseTtl / 3);
    if (m_options.renewIntervalOverride.count() > 0) {
        // Worker 返回的实际 TTL 是权威值。配置周期只能缩短默认周期，不能把续租推迟到
        // 实际租约安全窗口之后。
        return std::min(m_options.renewIntervalOverride, baseInterval);
    }
    thread_local std::mt19937 randomEngine(std::random_device{}());
    std::uniform_int_distribution<int> jitterPercent(-10, 10);
    return baseInterval + baseInterval * jitterPercent(randomEngine) / 100;
}

void RegistrationSession::MarkLeaseInvalid()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_registered = false;
}

bool RegistrationSession::IsStopping() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_state == State::kStopping;
}

}  // namespace dcp

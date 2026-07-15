/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

/**
 * @file RegistrationSession.cpp
 * @brief 插件注册租约生命周期实现
 */

#include "RegistrationSession.h"

#include <algorithm>
#include <random>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "Config/AppConfig.h"
#include "Log/Log.h"
#include "Security/PluginRequestAuth.h"
#include "plugins/PluginConstants.h"

namespace dcp {

namespace {

constexpr int kRegistrationMaxBackoffMs = 60000;

bool InitRegistryChannel(const std::string& workerEndpoint, brpc::Channel* channel)
{
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = kPluginConnectTimeoutMs;
    options.timeout_ms = kPluginConnectTimeoutMs;
    options.max_retry = 0;
    return channel->Init(workerEndpoint.c_str(), &options) == 0;
}

}  // namespace

RegistrationSession::RegistrationSession(RegistrationSessionOptions options) : m_options(std::move(options)) {}

RegistrationSession::~RegistrationSession()
{
    Stop();
}

bool RegistrationSession::Start()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_started) {
            return m_registered;
        }
        m_started = true;
        m_stopping = false;
    }

    const bool initiallyRegistered = RegisterOnce();
    m_thread = std::thread(&RegistrationSession::Run, this);
    return initiallyRegistered;
}

void RegistrationSession::Stop()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_started) {
            return;
        }
        m_stopping = true;
    }
    m_condition.notify_all();
    if (m_thread.joinable()) {
        m_thread.join();
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_started = false;
}

bool RegistrationSession::IsRegistered() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_registered;
}

std::uint64_t RegistrationSession::GetGeneration() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_generation;
}

void RegistrationSession::Run()
{
    int retryBackoffMs = static_cast<int>(m_options.initialRetryBackoff.count());
    while (true) {
        if (IsStopping()) {
            break;
        }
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
}

bool RegistrationSession::RegisterOnce()
{
    brpc::Channel channel;
    if (!InitRegistryChannel(m_options.workerEndpoint, &channel)) {
        return false;
    }

    dcp::worker::v1::ModelRegistryService_Stub stub(&channel);
    dcp::worker::v1::RegisterModelResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(kPluginRegistrationRpcTimeoutMs);
    dcp::worker::v1::RegisterModelRequest request(m_options.registrationRequest);
    SignPluginRequest(m_options.registrationSecret, &request);
    stub.RegisterModel(&controller, &request, &response, nullptr);
    if (controller.Failed() || response.code() != 0) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_generation = response.generation();
    m_leaseToken = response.lease_token();
    m_leaseTtl =
        std::chrono::milliseconds(response.lease_ttl_ms() > 0 ? response.lease_ttl_ms() : kDefaultPluginLeaseTtlMs);
    m_registered = true;
    INFOLOG("插件注册会话已建立: plugin_id=%s instance_id=%s generation=%llu",
            m_options.registrationRequest.plugin_id().c_str(), m_options.registrationRequest.instance_id().c_str(),
            static_cast<unsigned long long>(m_generation));
    return true;
}

bool RegistrationSession::RenewOnce()
{
    std::uint64_t generation = 0;
    std::string leaseToken;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        generation = m_generation;
        leaseToken = m_leaseToken;
    }
    if (generation == 0 || leaseToken.empty()) {
        return false;
    }

    brpc::Channel channel;
    if (!InitRegistryChannel(m_options.workerEndpoint, &channel)) {
        return false;
    }
    dcp::worker::v1::ModelRegistryService_Stub stub(&channel);
    dcp::worker::v1::RenewModelRequest request;
    request.set_plugin_id(m_options.registrationRequest.plugin_id());
    request.set_instance_id(m_options.registrationRequest.instance_id());
    request.set_generation(generation);
    request.set_lease_token(leaseToken);
    SignPluginRequest(m_options.registrationSecret, &request);
    dcp::worker::v1::RenewModelResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(kPluginRegistrationRpcTimeoutMs);
    stub.RenewModel(&controller, &request, &response, nullptr);
    if (controller.Failed() || response.code() != 0) {
        return false;
    }

    if (response.lease_ttl_ms() > 0) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_leaseTtl = std::chrono::milliseconds(response.lease_ttl_ms());
    }
    return true;
}

void RegistrationSession::UnregisterOnce()
{
    std::uint64_t generation = 0;
    std::string leaseToken;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_registered) {
            return;
        }
        generation = m_generation;
        leaseToken = m_leaseToken;
    }

    brpc::Channel channel;
    if (!InitRegistryChannel(m_options.workerEndpoint, &channel)) {
        MarkLeaseInvalid();
        return;
    }
    dcp::worker::v1::ModelRegistryService_Stub stub(&channel);
    dcp::worker::v1::UnregisterModelRequest request;
    request.set_plugin_id(m_options.registrationRequest.plugin_id());
    if (generation != 0 && !leaseToken.empty()) {
        request.set_instance_id(m_options.registrationRequest.instance_id());
        request.set_generation(generation);
        request.set_lease_token(leaseToken);
    }
    SignPluginRequest(m_options.registrationSecret, &request);
    dcp::worker::v1::UnregisterModelResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(kPluginRegistrationRpcTimeoutMs);
    stub.UnregisterModel(&controller, &request, &response, nullptr);
    std::lock_guard<std::mutex> lock(m_mutex);
    m_registered = false;
}

bool RegistrationSession::WaitFor(std::chrono::milliseconds duration)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_condition.wait_for(lock, duration, [this]() { return m_stopping; });
}

std::chrono::milliseconds RegistrationSession::GetRenewInterval() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_options.renewIntervalOverride.count() > 0) {
        return m_options.renewIntervalOverride;
    }

    const auto baseInterval = std::max(std::chrono::milliseconds(1), m_leaseTtl / 3);
    thread_local std::mt19937 randomEngine(std::random_device{}());
    std::uniform_int_distribution<int> jitterPercent(-10, 10);
    return baseInterval + baseInterval * jitterPercent(randomEngine) / 100;
}

void RegistrationSession::MarkLeaseInvalid()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_registered = false;
    m_generation = 0;
    m_leaseToken.clear();
}

bool RegistrationSession::IsStopping() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_stopping;
}

}  // namespace dcp

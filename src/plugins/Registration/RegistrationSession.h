/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

/**
 * @file RegistrationSession.h
 * @brief 插件注册、续租和条件注销生命周期
 */

#ifndef DCP_PLUGINS_REGISTRATION_REGISTRATION_SESSION_H
#define DCP_PLUGINS_REGISTRATION_REGISTRATION_SESSION_H

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

#include "plugin_registry.pb.h"

namespace dcp {

struct RegistrationSessionOptions
{
    dcp::worker::v1::RegisterModelRequest registrationRequest;
    std::string workerEndpoint;
    std::string registrationSecret;
    std::chrono::milliseconds renewIntervalOverride{0};
    std::chrono::milliseconds initialRetryBackoff{1000};
};

/**
 * @class RegistrationSession
 * @brief 管理插件到 Worker 的注册租约生命周期
 */
class RegistrationSession
{
public:
    explicit RegistrationSession(RegistrationSessionOptions options);
    ~RegistrationSession();

    RegistrationSession(const RegistrationSession&) = delete;
    RegistrationSession& operator=(const RegistrationSession&) = delete;

    /** @brief 尝试立即注册并启动可 join 的后台续租线程 */
    bool Start();

    /** @brief 中断等待、join 后台线程并尝试条件注销 */
    void Stop();

    bool IsRegistered() const;
    std::uint64_t GetGeneration() const;

private:
    void Run();
    bool RegisterOnce();
    bool RenewOnce();
    void UnregisterOnce();
    bool WaitFor(std::chrono::milliseconds duration);
    std::chrono::milliseconds GetRenewInterval() const;
    void MarkLeaseInvalid();
    bool IsStopping() const;

    RegistrationSessionOptions m_options;
    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    std::thread m_thread;
    bool m_started = false;
    bool m_stopping = false;
    bool m_registered = false;
    std::uint64_t m_generation = 0;
    std::string m_leaseToken;
    std::chrono::milliseconds m_leaseTtl{30000};
};

}  // namespace dcp

#endif  // DCP_PLUGINS_REGISTRATION_REGISTRATION_SESSION_H

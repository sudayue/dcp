/**
 * @file PluginRegistrationClientV2.h
 * @brief Plugin 主动调用 Worker v2 注册控制面的窄客户端
 */

#ifndef DCP_PLUGINS_CORE_PLUGIN_REGISTRATION_CLIENT_V2_H
#define DCP_PLUGINS_CORE_PLUGIN_REGISTRATION_CLIENT_V2_H

#include <string>

#include "common/Plugin/PluginIdentity.h"

namespace dcp {

struct PluginRegistrationClientV2Options
{
    std::string workerEndpoint;  ///< Worker 控制面 endpoint
    int timeoutMs = 3000;        ///< 单次 RPC 超时
};

struct RegisterPluginAttempt
{
    bool transportSucceeded = false;  ///< 是否收到对端协议响应
    bool success = false;             ///< 对端是否接受注册
    std::string message;              ///< 对端或传输层诊断
};

struct PluginHeartbeatAttempt
{
    bool transportSucceeded = false;  ///< 是否收到对端协议响应
    bool registered = false;          ///< runtime 是否仍被 Worker 登记
    std::string message;              ///< 传输层诊断
};

/** @brief 每次调用使用有界 deadline 且不自动重试的 Worker v2 客户端 */
class PluginRegistrationClientV2
{
public:
    explicit PluginRegistrationClientV2(PluginRegistrationClientV2Options options);

    /**
     * @brief 注册经 Probe 可验证的 Plugin runtime
     * @param plugin 逻辑 Plugin 信息
     * @param endpoint Plugin Runtime endpoint
     * @param instanceId 本次进程启动生成的 fencing token
     * @return 传输状态与对端注册结果
     */
    RegisterPluginAttempt RegisterPlugin(const PluginInfo& plugin, const std::string& endpoint,
                                         const std::string& instanceId) const;

    /**
     * @brief 刷新当前 endpoint + instance 的存活时间
     * @param endpoint Plugin Runtime endpoint
     * @param instanceId 本次进程启动生成的 fencing token
     * @return 传输状态与 Worker 登记状态
     */
    PluginHeartbeatAttempt PluginHeartbeat(const std::string& endpoint, const std::string& instanceId) const;

private:
    PluginRegistrationClientV2Options m_options;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_CORE_PLUGIN_REGISTRATION_CLIENT_V2_H

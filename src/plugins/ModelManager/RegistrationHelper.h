/**
 * @file RegistrationHelper.h
 * @brief Worker 自注册辅助（供 ModelManager 和 PluginHost 共用）
 */

#ifndef DCP_PLUGINS_MODEL_MANAGER_REGISTRATION_HELPER_H
#define DCP_PLUGINS_MODEL_MANAGER_REGISTRATION_HELPER_H

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "plugin_registry.pb.h"

namespace dcp {

struct RegistrationContext
{
    std::string pluginId;
    std::string instanceId;
    dcp::worker::v1::RegisterModelRequest regReq;
    std::string workerEndpoint;
    std::uint64_t generation = 0;
    std::string leaseToken;
};

/// 构建 RegisterModelRequest 并填充 workerEndpoint
/// @param workerEndpoint Worker 地址（"ip:port"），不读 dcp.yaml
std::unique_ptr<RegistrationContext> PrepareRegistration(const std::string& pluginId, const std::string& pluginVersion,
                                                         const std::string& modelInfoJson, int catalogId,
                                                         const std::vector<std::string>& algorithms, int actualPort,
                                                         const std::string& workerEndpoint);

/// 执行一次 RegisterModel RPC
bool DoRegisterToWorker(RegistrationContext& ctx);

/// 初始快速重试注册（Worker 可能稍后才就绪）
bool TryAutoRegister(RegistrationContext& ctx);

/// 使用最近一次注册返回的实例身份执行条件注销
bool DoUnregisterFromWorker(const RegistrationContext& ctx);

/// 后台持续重试注册（指数退避 1s→60s），stopFlag 为 true 时退出
void BackgroundRegister(RegistrationContext ctx, const std::atomic<bool>& stopFlag);

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_MANAGER_REGISTRATION_HELPER_H

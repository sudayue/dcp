/**
 * @file RegistrationHelper.h
 * @brief ModelManager 注册请求构造辅助
 */

#ifndef DCP_PLUGINS_MODEL_MANAGER_REGISTRATION_HELPER_H
#define DCP_PLUGINS_MODEL_MANAGER_REGISTRATION_HELPER_H

#include <memory>
#include <string>
#include <vector>

#include "plugin_registration.pb.h"

namespace dcp {

struct RegistrationContext
{
    std::string pluginId;
    std::string instanceId;
    dcp::worker::v1::RegisterPluginRequest regReq;
    std::string workerEndpoint;
};

/**
 * @brief 构建带实例身份的注册请求
 * @param pluginId 稳定可读的插件身份（model_info.json 的 name 规范化）
 * @param metadataDigest 元数据摘要（SHA256），与 pluginId 独立，用于区分同一身份的不同版本
 * @param workerEndpoint Worker 地址
 * @param instanceId 插件进程本次启动的实例标识
 * @param advertisedEndpoint Worker 可反连地址
 * @return 参数有效时返回注册上下文
 */
std::unique_ptr<RegistrationContext> PrepareRegistration(const std::string& pluginId, const std::string& pluginVersion,
                                                         const std::string& metadataDigest,
                                                         const std::string& modelInfoJson, int catalogId,
                                                         const std::vector<std::string>& algorithms,
                                                         const std::string& workerEndpoint,
                                                         const std::string& instanceId,
                                                         const std::string& advertisedEndpoint);

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_MANAGER_REGISTRATION_HELPER_H

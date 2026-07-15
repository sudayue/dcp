/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

/**
 * @file RegistrationHelper.h
 * @brief ModelManager 注册请求构造辅助
 */

#ifndef DCP_PLUGINS_MODEL_MANAGER_REGISTRATION_HELPER_H
#define DCP_PLUGINS_MODEL_MANAGER_REGISTRATION_HELPER_H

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
};

/**
 * @brief 构建带实例身份的注册请求
 * @param workerEndpoint Worker 地址
 * @param instanceId 插件进程本次启动的实例标识
 * @param advertisedEndpoint Worker 可反连地址
 * @return 参数有效时返回注册上下文
 */
std::unique_ptr<RegistrationContext> PrepareRegistration(const std::string& pluginId, const std::string& pluginVersion,
                                                         const std::string& modelInfoJson, int catalogId,
                                                         const std::vector<std::string>& algorithms, int actualPort,
                                                         const std::string& workerEndpoint,
                                                         const std::string& instanceId,
                                                         const std::string& advertisedEndpoint);

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_MANAGER_REGISTRATION_HELPER_H

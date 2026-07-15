/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

/**
 * @file RegistrationHelper.cpp
 * @brief ModelManager 注册请求构造辅助实现
 */

#include "RegistrationHelper.h"

#include "Log/Log.h"
#include "Uuid/Uuid.h"

namespace dcp {

std::unique_ptr<RegistrationContext> PrepareRegistration(const std::string& pluginId, const std::string& pluginVersion,
                                                         const std::string& modelInfoJson, int catalogId,
                                                         const std::vector<std::string>& algorithms, int actualPort,
                                                         const std::string& workerEndpoint,
                                                         const std::string& instanceId,
                                                         const std::string& advertisedEndpoint)
{
    if (workerEndpoint.empty() || instanceId.empty() || advertisedEndpoint.empty()) {
        return nullptr;
    }

    auto context = std::make_unique<RegistrationContext>();
    context->pluginId = pluginId;
    context->instanceId = instanceId;
    context->workerEndpoint = workerEndpoint;
    context->regReq.set_plugin_id(pluginId);
    context->regReq.set_model_version(pluginVersion);
    context->regReq.set_port(actualPort);
    context->regReq.set_instance_id(context->instanceId);
    context->regReq.set_advertised_endpoint(advertisedEndpoint);
    context->regReq.set_metadata_digest(pluginId);
    context->regReq.set_model_info(modelInfoJson);
    context->regReq.set_id(catalogId);
    context->regReq.set_type("model");
    for (const auto& algorithm : algorithms) {
        context->regReq.add_functions(algorithm);
    }

    INFOLOG("准备插件注册: plugin_id=%s instance_id=%s worker=%s endpoint=%s", pluginId.c_str(),
            context->instanceId.c_str(), workerEndpoint.c_str(), context->regReq.advertised_endpoint().c_str());
    return context;
}

}  // namespace dcp

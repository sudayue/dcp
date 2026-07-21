/**
 * @file RegistrationHelper.cpp
 * @brief ModelManager 注册请求构造辅助实现
 */

#include "RegistrationHelper.h"

#include "plugins/PluginConstants.h"
#include "Log/Log.h"
#include "Base/Uuid.h"

namespace dcp {

std::unique_ptr<RegistrationContext> PrepareRegistration(const std::string& modelName, const std::string& pluginVersion,
                                                         const std::string& metadataDigest,
                                                         const std::string& modelInfoJson, int catalogId,
                                                         const std::vector<std::string>& algorithms,
                                                         const std::string& workerEndpoint,
                                                         const std::string& instanceId,
                                                         const std::string& advertisedEndpoint)
{
    if (workerEndpoint.empty() || instanceId.empty() || advertisedEndpoint.empty()) {
        return nullptr;
    }

    auto context = std::make_unique<RegistrationContext>();
    context->modelName = modelName;
    context->instanceId = instanceId;
    context->workerEndpoint = workerEndpoint;
    context->regReq.set_route_key("model/" + std::to_string(catalogId));
    context->regReq.set_instance_id(context->instanceId);
    context->regReq.set_rpc_endpoint(advertisedEndpoint);
    context->regReq.set_protocol_version(kPluginProtocolVersion);
    context->regReq.set_plugin_version(pluginVersion);
    context->regReq.set_metadata_digest(metadataDigest);
    auto* compatibilityMetadata = context->regReq.mutable_compatibility_metadata();
    compatibilityMetadata->set_model_info(modelInfoJson);
    compatibilityMetadata->set_catalog_id(catalogId);
    compatibilityMetadata->set_plugin_type("model");
    for (const auto& algorithm : algorithms) {
        compatibilityMetadata->add_algorithms(algorithm);
    }

    INFOLOG("准备插件注册: model=%s route_key=%s instance_id=%s worker=%s endpoint=%s", modelName.c_str(),
            context->regReq.route_key().c_str(), context->instanceId.c_str(), workerEndpoint.c_str(),
            context->regReq.rpc_endpoint().c_str());
    return context;
}

}  // namespace dcp

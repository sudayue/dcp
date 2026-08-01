/**
 * @file RegistrationHelper.cpp
 * @brief ModelHost 注册请求构造实现
 */

#include "RegistrationHelper.h"

#include <utility>

#include "Log/Log.h"
#include "plugins/PluginConstants.h"

namespace dcp {

bool RegistrationPreparationResult::IsPrepared() const
{
    return status == RegistrationPreparationStatus::kPrepared && context.has_value();
}

RegistrationPreparationResult PrepareRegistration(const ModelRegistrationInput& input)
{
    RegistrationPreparationResult result;
    if (input.workerEndpoint.empty()) {
        result.status = RegistrationPreparationStatus::kNotRequested;
        result.message = "未配置 Worker 注册目标";
        return result;
    }
    if (input.pluginId <= 0 || input.instanceId.empty() || input.advertisedEndpoint.empty() ||
        input.runtimeVersion.empty() || input.metadataDigest.empty() || input.modelInfoJson.empty() ||
        input.algorithms.size() != 1 || input.algorithms.front().empty()) {
        result.status = RegistrationPreparationStatus::kInvalidArgument;
        result.message = "注册参数不完整或 plugin_id 非法";
        return result;
    }
    RegistrationContext context;
    context.modelName = input.modelName;
    context.instanceId = input.instanceId;
    context.workerEndpoint = input.workerEndpoint;
    context.registrationRequest.set_route_key("model/" + std::to_string(input.pluginId));
    context.registrationRequest.set_instance_id(input.instanceId);
    context.registrationRequest.set_rpc_endpoint(input.advertisedEndpoint);
    context.registrationRequest.set_protocol_version(kPluginProtocolVersion);
    context.registrationRequest.set_plugin_version(input.runtimeVersion);
    context.registrationRequest.set_metadata_digest(input.metadataDigest);

    auto* descriptor = context.registrationRequest.mutable_plugin_descriptor();
    descriptor->set_plugin_id(input.pluginId);
    descriptor->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    descriptor->mutable_model()->set_algorithm(input.algorithms.front());
    context.registrationRequest.set_model_info_json(input.modelInfoJson);

    INFOLOG("准备插件注册: model=%s route_key=%s instance_id=%s worker=%s endpoint=%s", input.modelName.c_str(),
            context.registrationRequest.route_key().c_str(), input.instanceId.c_str(), input.workerEndpoint.c_str(),
            input.advertisedEndpoint.c_str());

    result.status = RegistrationPreparationStatus::kPrepared;
    result.context = std::move(context);
    return result;
}

ModelRegistrationInput MakeRegistrationInput(const dcp::plugin::PluginDescriptor& descriptor,
                                             const RegistrationEndpointContext& endpointContext)
{
    ModelRegistrationInput input;
    input.pluginId = descriptor.identity.pluginId;
    input.modelName = descriptor.identity.name;
    input.runtimeVersion = descriptor.identity.packageVersion;
    input.metadataDigest = descriptor.contractDigest;
    input.modelInfoJson = descriptor.modelInfoJson;
    input.algorithms = descriptor.capabilities;
    input.workerEndpoint = endpointContext.workerEndpoint;
    input.instanceId = endpointContext.instanceId;
    input.advertisedEndpoint = endpointContext.advertisedEndpoint;
    return input;
}

}  // namespace dcp

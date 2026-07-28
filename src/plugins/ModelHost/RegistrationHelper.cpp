/**
 * @file RegistrationHelper.cpp
 * @brief ModelHost 注册请求构造实现
 */

#include "RegistrationHelper.h"

#include <limits>
#include <utility>

#include "Log/Log.h"
#include "plugins/PluginConstants.h"

namespace dcp {

bool RegistrationPreparationResult::IsPrepared() const
{
    return status == RegistrationPreparationStatus::kPrepared && context.has_value();
}

bool IsPluginIdCompatibleWithRegistrationProtocol(std::int64_t pluginId)
{
    return pluginId > 0 && pluginId <= std::numeric_limits<std::int32_t>::max();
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
        input.runtimeVersion.empty() || input.metadataDigest.empty()) {
        result.status = RegistrationPreparationStatus::kInvalidArgument;
        result.message = "注册参数不完整或 plugin_id 非法";
        return result;
    }
    if (!IsPluginIdCompatibleWithRegistrationProtocol(input.pluginId)) {
        result.status = RegistrationPreparationStatus::kIncompatiblePluginId;
        result.message = "plugin_id 超出 Phase 2 兼容协议的 int32 范围";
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

    auto* compatibilityMetadata = context.registrationRequest.mutable_compatibility_metadata();
    compatibilityMetadata->set_model_info(input.modelInfoJson);
    compatibilityMetadata->set_catalog_id(static_cast<std::int32_t>(input.pluginId));
    compatibilityMetadata->set_plugin_type("model");
    for (const auto& algorithm : input.algorithms) {
        compatibilityMetadata->add_algorithms(algorithm);
    }

    INFOLOG("准备插件注册: model=%s route_key=%s instance_id=%s worker=%s endpoint=%s", input.modelName.c_str(),
            context.registrationRequest.route_key().c_str(), input.instanceId.c_str(), input.workerEndpoint.c_str(),
            input.advertisedEndpoint.c_str());

    result.status = RegistrationPreparationStatus::kPrepared;
    result.context = std::move(context);
    return result;
}

}  // namespace dcp

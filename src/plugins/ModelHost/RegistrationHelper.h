/**
 * @file RegistrationHelper.h
 * @brief ModelHost 注册请求构造接口
 */

#ifndef DCP_PLUGINS_MODEL_HOST_REGISTRATION_HELPER_H
#define DCP_PLUGINS_MODEL_HOST_REGISTRATION_HELPER_H

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "plugin_registration.pb.h"

namespace dcp {

/**
 * @struct ModelRegistrationInput
 * @brief 构造一次 ModelHost 注册请求所需的完整输入
 */
struct ModelRegistrationInput
{
    std::int64_t pluginId = 0;
    std::string modelName;
    std::string runtimeVersion;
    std::string metadataDigest;
    std::string modelInfoJson;
    std::vector<std::string> algorithms;
    std::string workerEndpoint;
    std::string instanceId;
    std::string advertisedEndpoint;
};

/**
 * @struct RegistrationContext
 * @brief 注册会话所需的请求与 Worker 目标
 */
struct RegistrationContext
{
    std::string modelName;
    std::string instanceId;
    dcp::worker::v1::RegisterPluginRequest registrationRequest;
    std::string workerEndpoint;
};

/**
 * @enum RegistrationPreparationStatus
 * @brief 注册请求准备结果状态
 */
enum class RegistrationPreparationStatus
{
    kPrepared,
    kNotRequested,
    kInvalidArgument,
    kIncompatiblePluginId
};

/**
 * @brief 判断权威插件 ID 是否可写入 Phase 2 兼容注册字段
 * @param pluginId plugin.db 中的权威插件 ID
 * @return ID 为正数且不超过 int32 上限时返回 true
 */
bool IsPluginIdCompatibleWithRegistrationProtocol(std::int64_t pluginId);

/**
 * @struct RegistrationPreparationResult
 * @brief 注册请求构造结果
 */
struct RegistrationPreparationResult
{
    RegistrationPreparationStatus status = RegistrationPreparationStatus::kInvalidArgument;
    std::optional<RegistrationContext> context;
    std::string message;

    /**
     * @brief 判断是否已成功构造注册上下文
     * @return 成功时返回 true
     */
    bool IsPrepared() const;
};

/**
 * @brief 构造带权威插件身份和实例身份的注册请求
 * @param input 模型元数据、实例信息和 Worker 目标
 * @return 明确区分成功、未请求注册、参数错误和协议兼容范围错误的结果
 */
RegistrationPreparationResult PrepareRegistration(const ModelRegistrationInput& input);

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_HOST_REGISTRATION_HELPER_H

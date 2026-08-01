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
#include "plugins/Core/PluginTypes.h"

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
    kInvalidArgument
};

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
 * @brief 构造带 plugin_id、route_key 和 instance_id 的注册请求
 * @param input 模型元数据、实例信息和 Worker 目标
 * @return 明确区分成功、未请求注册和参数错误的结果
 */
RegistrationPreparationResult PrepareRegistration(const ModelRegistrationInput& input);

/**
 * @struct RegistrationEndpointContext
 * @brief 注册时的网络与实例上下文
 */
struct RegistrationEndpointContext
{
    std::string workerEndpoint;      ///< Worker 注册目标
    std::string instanceId;          ///< 本次进程实例 ID
    std::string advertisedEndpoint;  ///< 对外可达的 RPC endpoint
};

/**
 * @brief 从 PluginDescriptor 和端点上下文构造 ModelRegistrationInput
 * @param descriptor ModelExecutor 加载后的插件描述符
 * @param endpointContext 注册目标与实例信息
 * @return 填充完毕的 ModelRegistrationInput
 */
ModelRegistrationInput MakeRegistrationInput(const dcp::plugin::PluginDescriptor& descriptor,
                                             const RegistrationEndpointContext& endpointContext);

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_HOST_REGISTRATION_HELPER_H

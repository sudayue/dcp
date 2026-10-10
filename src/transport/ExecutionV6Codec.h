/** @file ExecutionV6Codec.h
 * @brief 仅供 RPC 适配层使用的 v6 字段转换和边界校验。
 */
#ifndef DCP_TRANSPORT_EXECUTION_V6_CODEC_H
#define DCP_TRANSPORT_EXECUTION_V6_CODEC_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "common_v6.pb.h"
#include "contracts/ExecutionContract.h"
#include "contracts/ExecutionState.h"
#include "contracts/PluginContract.h"
#include "execution_v6.pb.h"
#include "task_v6.pb.h"

namespace dcp::protocol::v6 {
/** @brief 读写完整 schema；业务操作的合同匹配由所属模块决定。 */
void WritePayloadSchema(const PayloadSchema& schema, common::v6::PayloadSchema* output);
std::optional<PayloadSchema> ReadPayloadSchema(const common::v6::PayloadSchema& input);
void WriteDataReference(const data::DataReference& reference, execution::v6::DataReference* output);
std::optional<data::DataReference> ReadDataReference(const execution::v6::DataReference& input);
void WritePayload(execution_contract::ExecutionPayload payload, execution::v6::ExecutionPayload* output);
std::optional<execution_contract::ExecutionPayload> ReadPayload(
    const execution::v6::ExecutionPayload& input, std::size_t maxBytes, std::string& error
);

constexpr std::uint32_t kExecutionProtocolVersion = 6;
constexpr std::size_t kMaxDiagnosticBytes = 64 * 1024;
constexpr std::size_t kMaxMessageBytes = 4096;

execution::v6::ExecutionError::Code WriteExecutionCode(execution_contract::ExecutionCode code);
std::optional<execution_contract::ExecutionCode> ReadExecutionCode(execution::v6::ExecutionError::Code code);
void WriteExecutionState(const execution_contract::ExecutionState& state, execution::v6::ExecutionState* output);
std::optional<execution_contract::ExecutionState> ReadExecutionState(const execution::v6::ExecutionState& input);

/** @brief 只用于线上解码的字段快照；业务模块转换为自身的发布与实例记录。 */
struct PluginWirePublication
{
    PluginRelease release;
    PluginMetadata metadata;
    std::vector<PluginOperation> operations;
    PluginCapacity limits;
};
struct PluginWireAdvertisement
{
    PluginWirePublication definition;
    std::vector<PluginOperationCapability> enabledOperations;
    std::size_t maxLiveSessions = 0;
};
struct PluginWireInstance
{
    std::string instanceId;
    std::string rpcEndpoint;
    std::string instanceName;
    PluginWireAdvertisement advertisement;
};
void WritePublicationFields(
    const PluginRelease& release, const PluginMetadata& metadata, const std::vector<PluginOperation>& operations,
    const PluginCapacity& capacity, common::v6::PluginPublication* output
);
/** @brief 仅字段编码，不决定默认实例配置、发布冲突或路由。 */
template <typename TPublication>
void WritePublication(const TPublication& publication, common::v6::PluginPublication* output)
{
    WritePublicationFields(
        publication.release, publication.metadata, publication.operations, publication.limits, output
    );
}
void WriteAdvertisementFields(
    const std::vector<PluginOperationCapability>& operations, std::size_t maxLiveSessions,
    common::v6::PluginAdvertisement* output
);
template <typename TAdvertisement>
void WriteAdvertisement(const TAdvertisement& advertisement, common::v6::PluginAdvertisement* output)
{
    output->Clear();
    WritePublication(advertisement.definition, output->mutable_definition());
    WriteAdvertisementFields(advertisement.enabledOperations, advertisement.maxLiveSessions, output);
}
template <typename TInstance>
void WriteInstanceAdvertisement(const TInstance& instance, common::v6::PluginInstanceAdvertisement* output)
{
    output->Clear();
    output->set_instance_id(instance.instanceId);
    output->set_endpoint(instance.rpcEndpoint);
    output->set_instance_name(instance.instanceName);
    WriteAdvertisement(instance.advertisement, output->mutable_plugin());
}
std::optional<PluginWirePublication> ReadPublication(const common::v6::PluginPublication& input, std::string& error);
std::optional<PluginWireAdvertisement> ReadAdvertisement(
    const common::v6::PluginAdvertisement& input, std::string& error
);
std::optional<PluginWireInstance> ReadInstanceAdvertisement(
    const common::v6::PluginInstanceAdvertisement& input, std::string& error
);

void WriteInvocation(
    execution_contract::BoundExecution invocation, std::string_view expectedInstanceId,
    execution::v6::ExecuteRequest* output
);
/** @brief 校验 v6 输入并拥有字节副本；作用域当前绑定仍须由接收 RPC 服务验证。 */
std::optional<execution_contract::BoundExecution> ReadInvocation(
    const execution::v6::ExecuteRequest& input, std::size_t maxInputBytes, std::string& error
);
/**
 * @brief 编码已经确认的完整结果，保留实际实现回执和业务终态。
 * @throws std::invalid_argument 成功值缺少完整 schema/回执或与冻结合同不一致。
 * @note 不补齐业务字段、不把成功改为失败；RPC 边界将编码异常报告为传输失败。
 *       错误消息和诊断均有独立大小上限。
 */
void WriteAuthorization(
    const execution_contract::ExecutionAuthorization& authorization, std::string_view receiver,
    task::v6::AuthorizeExecutionRequest* output
);
std::optional<execution_contract::ExecutionAuthorization> ReadAuthorization(
    const task::v6::AuthorizeExecutionRequest& input, std::size_t maxBytes, std::string& error
);
void WriteOutcome(
    std::string_view requestId, const PluginSelection& selected, const PayloadSchema& outputSchema,
    std::string_view localPluginInstanceId, execution_contract::ExecutionOutcome&& outcome,
    execution::v6::ExecuteResponse* output
);
/**
 * @brief 校验响应关联、精确实现、输出 schema、实例和预算后移交结果字节。
 * @note 无法确认的响应成为失败并标记 execution_may_continue，不自动重发。
 */
execution_contract::ExecutionOutcome ReadOutcome(
    execution::v6::ExecuteResponse input, std::string_view requestId, const PluginSelection& selected,
    const PayloadSchema& outputSchema, std::size_t maxResultBytes
);

}  // namespace dcp::protocol::v6

namespace dcp::protocol::v6 {
/** @brief 子调用独立编码；调用身份由真实父执行和本跳客户端填写。 */
void WriteChildInvocation(
    execution_contract::ChildInvocation invocation, std::string_view expectedInstanceId,
    task::v6::InvokeChildRequest* output
);
std::optional<execution_contract::ChildInvocation> ReadChildInvocation(
    const task::v6::InvokeChildRequest& input, std::size_t maxInputBytes, std::string& error
);
}  // namespace dcp::protocol::v6

#endif  // DCP_TRANSPORT_EXECUTION_V6_CODEC_H

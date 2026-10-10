/** @file ExecutionV7Codec.h
 * @brief 仅供 RPC 适配层使用的 v7 字段转换和边界校验。
 */
#ifndef DCP_TRANSPORT_EXECUTION_V7_CODEC_H
#define DCP_TRANSPORT_EXECUTION_V7_CODEC_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "common_v7.pb.h"
#include "contracts/ExecutionContract.h"
#include "contracts/PluginContract.h"
#include "execution_v7.pb.h"
#include "task_v7.pb.h"

namespace dcp::protocol::v7 {
/** @brief 读写完整 schema；业务操作的合同匹配由所属模块决定。 */
void WritePayloadSchema(const PayloadSchema& schema, common::v7::PayloadSchema* output);
std::optional<PayloadSchema> ReadPayloadSchema(const common::v7::PayloadSchema& input);
void WriteDataReference(const data::DataReference& reference, execution::v7::DataReference* output);
std::optional<data::DataReference> ReadDataReference(const execution::v7::DataReference& input);
void WritePayload(execution_contract::ExecutionPayload payload, execution::v7::ExecutionPayload* output);
std::optional<execution_contract::ExecutionPayload> ReadPayload(
    const execution::v7::ExecutionPayload& input, std::size_t maxBytes, std::string& error
);

constexpr std::uint32_t kExecutionProtocolVersion = 7;
constexpr std::size_t kMaxDiagnosticBytes = 64 * 1024;
constexpr std::size_t kMaxMessageBytes = 4096;

execution::v7::ExecutionError::Code WriteExecutionCode(execution_contract::ExecutionCode code);
std::optional<execution_contract::ExecutionCode> ReadExecutionCode(execution::v7::ExecutionError::Code code);
void WriteExecutionState(const execution_contract::ExecutionState& state, execution::v7::ExecutionState* output);
std::optional<execution_contract::ExecutionState> ReadExecutionState(const execution::v7::ExecutionState& input);

/** @brief 编码已经建立的共同插件合同，不决定目录准入或实例默认策略。 */
void WritePublication(const PluginDefinition& publication, common::v7::PluginPublication* output);
void WriteAdvertisement(const PluginAdvertisement& advertisement, common::v7::PluginAdvertisement* output);
void WriteInstanceAdvertisement(
    const PluginInstanceAdvertisement& instance, common::v7::PluginInstanceAdvertisement* output
);
std::optional<PluginDefinition> ReadPublication(const common::v7::PluginPublication& input, std::string& error);
std::optional<PluginAdvertisement> ReadAdvertisement(const common::v7::PluginAdvertisement& input, std::string& error);
std::optional<PluginInstanceAdvertisement> ReadInstanceAdvertisement(
    const common::v7::PluginInstanceAdvertisement& input, std::string& error
);

void WriteInvocation(
    execution_contract::BoundExecution invocation, std::string_view expectedInstanceId,
    execution::v7::ExecuteRequest* output
);
/** @brief 校验 v7 输入并拥有字节副本；作用域当前绑定仍须由接收 RPC 服务验证。 */
std::optional<execution_contract::BoundExecution> ReadInvocation(
    const execution::v7::ExecuteRequest& input, std::size_t maxInputBytes, std::string& error
);
/**
 * @brief 编码已经确认的完整结果，保留实际实现回执和业务终态。
 * @throws std::invalid_argument 成功值缺少完整 schema/回执或与冻结合同不一致。
 * @note 不补齐业务字段、不把成功改为失败；RPC 边界将编码异常报告为传输失败。
 *       错误消息和诊断均有独立大小上限。
 */
void WriteAuthorization(
    const execution_contract::ExecutionAuthorization& authorization, std::string_view receiver,
    task::v7::AuthorizeExecutionRequest* output
);
std::optional<execution_contract::ExecutionAuthorization> ReadAuthorization(
    const task::v7::AuthorizeExecutionRequest& input, std::size_t maxBytes, std::string& error
);
void WriteOutcome(
    std::string_view requestId, const PluginSelection& selected, const PayloadSchema& outputSchema,
    std::string_view localPluginInstanceId, execution_contract::ExecutionOutcome&& outcome,
    execution::v7::ExecuteResponse* output
);
/**
 * @brief 校验响应关联、精确实现、输出 schema、实例和预算后移交结果字节。
 * @note 无法确认的响应成为失败并标记 execution_may_continue，不自动重发。
 */
execution_contract::ExecutionOutcome ReadOutcome(
    execution::v7::ExecuteResponse input, std::string_view requestId, const PluginSelection& selected,
    const PayloadSchema& outputSchema, std::size_t maxResultBytes
);

}  // namespace dcp::protocol::v7

namespace dcp::protocol::v7 {
/** @brief 子调用独立编码；调用身份由真实父执行和本跳客户端填写。 */
void WriteChildInvocation(
    execution_contract::ChildInvocation invocation, std::string_view expectedInstanceId,
    task::v7::InvokeChildRequest* output
);
std::optional<execution_contract::ChildInvocation> ReadChildInvocation(
    const task::v7::InvokeChildRequest& input, std::size_t maxInputBytes, std::string& error
);
}  // namespace dcp::protocol::v7

#endif  // DCP_TRANSPORT_EXECUTION_V7_CODEC_H

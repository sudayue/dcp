/** @file ExecutionV4Codec.h
 * @brief 仅供 RPC 适配层使用的 v4 字段转换和边界校验。
 */
#ifndef DCP_INFRA_PROTOCOL_EXECUTION_V4_CODEC_H
#define DCP_INFRA_PROTOCOL_EXECUTION_V4_CODEC_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "common_v4.pb.h"
#include "contracts/ExecutionContract.h"
#include "contracts/ExecutionState.h"
#include "contracts/PluginDescriptor.h"
#include "execution_v4.pb.h"

namespace dcp::protocol::v4 {
void WriteDataReference(const data::DataReference& reference, execution::v4::DataReference* output);
std::optional<data::DataReference> ReadDataReference(const execution::v4::DataReference& input);
void WritePayload(execution_contract::ExecutionPayload payload, execution::v4::ExecutionPayload* output);
std::optional<execution_contract::ExecutionPayload> ReadPayload(
    const execution::v4::ExecutionPayload& input, std::size_t maxBytes, std::string& error
);

constexpr std::uint32_t kExecutionProtocolVersion = 4;
constexpr std::size_t kMaxDiagnosticBytes = 64 * 1024;
constexpr std::size_t kMaxMessageBytes = 4096;

void WriteScope(const execution_contract::TaskScope& scope, execution::v4::TaskScope* output);
std::optional<execution_contract::TaskScope> ReadScope(const execution::v4::TaskScope& input);
execution::v4::ExecutionError::Code WriteExecutionCode(execution_contract::ExecutionCode code);
std::optional<execution_contract::ExecutionCode> ReadExecutionCode(execution::v4::ExecutionError::Code code);
void WriteExecutionState(const execution_contract::ExecutionState& state, execution::v4::ExecutionState* output);
std::optional<execution_contract::ExecutionState> ReadExecutionState(const execution::v4::ExecutionState& input);

/** @brief 写入已校验的插件描述；调用方保有描述，生成消息拥有自己的字段。 */
void WriteDescriptor(const PluginDescriptor& descriptor, common::v4::PluginDescriptor* output);
void WriteAdvertisement(const PluginAdvertisement& advertisement, common::v4::PluginAdvertisement* output);
std::optional<PluginAdvertisement> ReadAdvertisement(const common::v4::PluginAdvertisement& input, std::string& error);
void WriteInstanceAdvertisement(
    const PluginInstanceAdvertisement& instance, common::v4::PluginInstanceAdvertisement* output
);
std::optional<PluginInstanceAdvertisement> ReadInstanceAdvertisement(
    const common::v4::PluginInstanceAdvertisement& input, std::string& error
);
/** @brief 将外部描述校验并转换为值；未知来源、编码或容量返回空及中文错误。 */
std::optional<PluginDescriptor> ReadDescriptor(const common::v4::PluginDescriptor& input, std::string& error);
/** @brief 移交业务字节并写入精确执行元数据；expectedInstanceId 是本跳目标实例。 */
void WriteInvocation(
    execution_contract::ExecutionInvocation invocation, std::string_view expectedInstanceId,
    execution::v4::ExecuteRequest* output
);
/** @brief 校验 v4 输入并拥有字节副本；作用域当前绑定仍须由接收 RPC 服务验证。 */
std::optional<execution_contract::ExecutionInvocation> ReadInvocation(
    const execution::v4::ExecuteRequest& input, std::size_t maxInputBytes, std::string& error
);
/**
 * @brief 编码已经确认的完整结果，保留实际实现回执和业务终态。
 * @throws std::invalid_argument 成功值缺少完整 schema/回执或与冻结合同不一致。
 * @note 不补齐业务字段、不把成功改为失败；RPC 边界将编码异常报告为传输失败。
 *       错误消息和诊断均有独立大小上限。
 */
void WriteOutcome(
    std::string_view requestId, const PluginSelection& selected, const PayloadSchema& outputSchema,
    std::string_view localPluginInstanceId, execution_contract::ExecutionOutcome outcome,
    execution::v4::ExecuteResponse* output
);
/**
 * @brief 校验响应关联、精确实现、输出 schema、实例和预算后移交结果字节。
 * @note 无法确认的响应成为失败并标记 execution_may_continue，不自动重发。
 */
execution_contract::ExecutionOutcome ReadOutcome(
    execution::v4::ExecuteResponse input, std::string_view requestId, const PluginSelection& selected,
    const PayloadSchema& outputSchema, std::size_t maxResultBytes
);

}  // namespace dcp::protocol::v4

#endif  // DCP_INFRA_PROTOCOL_EXECUTION_V4_CODEC_H

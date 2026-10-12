/** @file ExecutionCodec.h
 * @brief 仅供 RPC 适配层使用的 v8 字段转换和边界校验。
 */
#ifndef DCP_TRANSPORT_EXECUTION_CODEC_H
#define DCP_TRANSPORT_EXECUTION_CODEC_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "common_v8.pb.h"
#include "contracts/ExecutionContract.h"
#include "contracts/PluginContract.h"
#include "execution_v8.pb.h"
#include "task_stream_v8.pb.h"
#include "task_v8.pb.h"

namespace dcp::protocol::v8 {
/** @brief 读写完整 schema；业务操作的合同匹配由所属模块决定。 */
void WritePayloadSchema(const PayloadSchema& schema, common::v8::PayloadSchema* output);
std::optional<PayloadSchema> ReadPayloadSchema(const common::v8::PayloadSchema& input);
void WritePayload(execution_contract::ExecutionPayload payload, execution::v8::ExecutionPayload* output);
std::optional<execution_contract::ExecutionPayload> ReadPayload(
    const execution::v8::ExecutionPayload& input, std::size_t maxBytes, std::string& error
);

constexpr std::uint32_t kExecutionProtocolVersion = 8;
constexpr std::size_t kMaxDiagnosticBytes = 64 * 1024;
constexpr std::size_t kMaxMessageBytes = 4096;
/// 内联 RPC 仅用于有界小业务值；超过此值必须使用同调用流，不建立远端结果对象。
constexpr std::size_t kMaxInlineRpcBytes = 64 * 1024;

execution::v8::ExecutionError::Code WriteExecutionCode(execution_contract::ExecutionCode code);
std::optional<execution_contract::ExecutionCode> ReadExecutionCode(execution::v8::ExecutionError::Code code);
void WriteExecutionState(const execution_contract::ExecutionState& state, execution::v8::ExecutionState* output);
std::optional<execution_contract::ExecutionState> ReadExecutionState(const execution::v8::ExecutionState& input);

/** @brief 编码已经建立的共同插件合同，不决定目录准入或实例默认策略。 */
void WritePublication(const PluginDefinition& publication, common::v8::PluginPublication* output);
void WriteAdvertisement(const PluginAdvertisement& advertisement, common::v8::PluginAdvertisement* output);
void WriteInstanceAdvertisement(
    const PluginInstanceAdvertisement& instance, common::v8::PluginInstanceAdvertisement* output
);
std::optional<PluginDefinition> ReadPublication(const common::v8::PluginPublication& input, std::string& error);
std::optional<PluginAdvertisement> ReadAdvertisement(const common::v8::PluginAdvertisement& input, std::string& error);
std::optional<PluginInstanceAdvertisement> ReadInstanceAdvertisement(
    const common::v8::PluginInstanceAdvertisement& input, std::string& error
);

void WriteInvocation(
    execution_contract::BoundExecution invocation, std::string_view expectedInstanceId,
    execution::v8::ExecuteRequest* output
);
/** @brief 校验 v8 输入并拥有字节副本；作用域当前绑定仍须由接收 RPC 服务验证。 */
std::optional<execution_contract::BoundExecution> ReadInvocation(
    const execution::v8::ExecuteRequest& input, std::size_t maxInputBytes, std::string& error
);
/**
 * @brief 编码已经确认的完整结果，保留实际实现回执和业务终态。
 * @throws std::invalid_argument 成功值缺少完整 schema/回执或与冻结合同不一致。
 * @note 不补齐业务字段、不把成功改为失败；RPC 边界将编码异常报告为传输失败。
 *       错误消息和诊断均有独立大小上限。
 */
void WriteAuthorization(
    const execution_contract::ExecutionAuthorization& authorization, std::string_view receiver,
    task::v8::AuthorizeExecutionRequest* output
);
std::optional<execution_contract::ExecutionAuthorization> ReadAuthorization(
    const task::v8::AuthorizeExecutionRequest& input, std::size_t maxBytes, std::string& error
);
/** @brief 流握手只编码执行元数据；不复制正文，不携带生产者引用。 */
void WriteStreamAuthorization(
    const execution_contract::ExecutionAuthorization& authorization, std::string_view receiver,
    task_stream::v8::BoundTaskHeader* output
);
std::optional<execution_contract::ExecutionAuthorization> ReadStreamAuthorization(
    const task_stream::v8::BoundTaskHeader& input, std::size_t maxBytes, std::string& error
);
void WriteChildMetadata(
    const execution_contract::ChildCallMetadata& metadata, std::string_view receiver,
    task_stream::v8::ChildTaskHeader* output
);
std::optional<execution_contract::ChildCallMetadata> ReadChildMetadata(
    const task_stream::v8::ChildTaskHeader& input, std::size_t maxBytes, std::string& error
);

void WriteOutcome(
    std::string_view requestId, const PluginSelection& selected, const PayloadSchema& outputSchema,
    std::string_view localPluginInstanceId, execution_contract::ExecutionOutcome&& outcome,
    execution::v8::ExecuteResponse* output
);
/** @brief 流交付报告只有真实长度、schema、回执或错误；不构造空正文成功结果。 */
void WriteTaskReport(
    std::string_view requestId, const PluginSelection& selected, const PayloadSchema& outputSchema,
    std::string_view localPluginInstanceId, const TaskReport& report, task_stream::v8::DeliveryOutcome* output
);
TaskReport ReadTaskReport(
    const task_stream::v8::DeliveryOutcome& input, std::string_view requestId, const PluginSelection& selected,
    const PayloadSchema& outputSchema, std::size_t maxResultBytes
);
/**
 * @brief 校验响应关联、精确实现、输出 schema、实例和预算后移交结果字节。
 * @note 无法确认的响应成为失败并标记 execution_may_continue，不自动重发。
 */
execution_contract::ExecutionOutcome ReadOutcome(
    execution::v8::ExecuteResponse input, std::string_view requestId, const PluginSelection& selected,
    const PayloadSchema& outputSchema, std::size_t maxResultBytes
);

}  // namespace dcp::protocol::v8

namespace dcp::protocol::v8 {
/** @brief 子调用独立编码；调用身份由真实父执行和本跳客户端填写。 */
void WriteChildInvocation(
    execution_contract::ChildInvocation invocation, std::string_view expectedInstanceId,
    task::v8::InvokeChildRequest* output
);
std::optional<execution_contract::ChildInvocation> ReadChildInvocation(
    const task::v8::InvokeChildRequest& input, std::size_t maxInputBytes, std::string& error
);
}  // namespace dcp::protocol::v8

#endif  // DCP_TRANSPORT_EXECUTION_CODEC_H

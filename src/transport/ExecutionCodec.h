/** @file ExecutionCodec.h
 * @brief 仅供 RPC 适配层使用的 v10 字段转换和边界校验。
 */
#ifndef DCP_TRANSPORT_EXECUTION_CODEC_H
#define DCP_TRANSPORT_EXECUTION_CODEC_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "contracts/ExecutionContract.h"
#include "contracts/PluginContract.h"
#include "plugin_registration_messages_v10.pb.h"
#include "task_execution_messages_v10.pb.h"
#include "task_lifecycle_messages_v10.pb.h"
#include "workflow_messages_v10.pb.h"

namespace dcp::protocol::v10 {
/** @brief 显式读写编码标量；未指定或未知线上值拒绝。 */
execution::v10::PayloadEncoding WritePayloadEncoding(PayloadEncoding encoding);
std::optional<PayloadEncoding> ReadPayloadEncoding(execution::v10::PayloadEncoding input);

constexpr std::size_t kMaxDiagnosticBytes = 64 * 1024;
constexpr std::size_t kMaxMessageBytes = 4096;

execution::v10::ExecutionError::Code WriteExecutionCode(execution_contract::ExecutionCode code);
std::optional<execution_contract::ExecutionCode> ReadExecutionCode(execution::v10::ExecutionError::Code code);
void WriteExecutionState(const execution_contract::ExecutionState& state, execution::v10::ExecutionState* output);
std::optional<execution_contract::ExecutionState> ReadExecutionState(const execution::v10::ExecutionState& input);

/** @brief 编码已经建立的共同插件合同，不决定目录准入或实例默认策略。 */
void WritePublication(const PluginDefinition& publication, common::v10::PluginPublication* output);
void WriteAdvertisement(const PluginAdvertisement& advertisement, common::v10::PluginAdvertisement* output);
void WriteInstanceAdvertisement(
    const PluginInstanceAdvertisement& instance, common::v10::PluginInstanceAdvertisement* output
);
std::optional<PluginDefinition> ReadPublication(const common::v10::PluginPublication& input, std::string& error);
std::optional<PluginAdvertisement> ReadAdvertisement(const common::v10::PluginAdvertisement& input, std::string& error);
std::optional<PluginInstanceAdvertisement> ReadInstanceAdvertisement(
    const common::v10::PluginInstanceAdvertisement& input, std::string& error
);

/** @brief 流握手只编码执行元数据；不复制正文，不携带生产者引用。 */
void WriteStreamAuthorization(
    const execution_contract::ExecutionAuthorization& authorization, std::string_view receiver,
    task::v10::BoundTaskHeader* output
);
std::optional<execution_contract::ExecutionAuthorization> ReadStreamAuthorization(
    const task::v10::BoundTaskHeader& input, std::size_t maxSize, std::string& error
);
void WriteChildMetadata(
    const execution_contract::ChildCallMetadata& metadata, std::string_view receiver,
    workflow::v10::ChildTaskHeader* output
);
std::optional<execution_contract::ChildCallMetadata> ReadChildMetadata(
    const workflow::v10::ChildTaskHeader& input, std::size_t maxSize, std::string& error
);

/** @brief 流交付报告只有真实长度、编码、回执或错误；不构造空正文成功结果。 */
void WriteTaskReport(
    std::string_view requestId, const PluginSelection& selected, const PayloadEncoding& outputEncoding,
    std::string_view localPluginInstanceId, const TaskReport& report, task::v10::DeliveryOutcome* output
);
/** @brief 区分合法远端报告和本地合成的协议拒绝；合法元数据仍不证明正文接管。 */
enum class TaskReportReadStatus
{
    kInvalid,
    kValid
};
TaskReport ReadTaskReport(
    const task::v10::DeliveryOutcome& input, std::string_view requestId, const PluginSelection& selected,
    const PayloadEncoding& outputEncoding, std::size_t maxResultSize, TaskReportReadStatus* status = nullptr
);

}  // namespace dcp::protocol::v10

#endif  // DCP_TRANSPORT_EXECUTION_CODEC_H

/** @file ExecutionCodec.h
 * @brief 仅供 RPC 适配层使用的 v9 字段转换和边界校验。
 */
#ifndef DCP_TRANSPORT_EXECUTION_CODEC_H
#define DCP_TRANSPORT_EXECUTION_CODEC_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "common_v9.pb.h"
#include "contracts/ExecutionContract.h"
#include "contracts/PluginContract.h"
#include "execution_v9.pb.h"
#include "task_stream_v9.pb.h"
#include "task_v9.pb.h"

namespace dcp::protocol::v9 {
/** @brief 显式读写编码标量；未指定或未知线上值拒绝。 */
common::v9::PayloadEncoding WritePayloadEncoding(PayloadEncoding encoding);
std::optional<PayloadEncoding> ReadPayloadEncoding(common::v9::PayloadEncoding input);

constexpr std::uint32_t kExecutionProtocolVersion = 9;
constexpr std::size_t kMaxDiagnosticBytes = 64 * 1024;
constexpr std::size_t kMaxMessageBytes = 4096;

execution::v9::ExecutionError::Code WriteExecutionCode(execution_contract::ExecutionCode code);
std::optional<execution_contract::ExecutionCode> ReadExecutionCode(execution::v9::ExecutionError::Code code);
void WriteExecutionState(const execution_contract::ExecutionState& state, execution::v9::ExecutionState* output);
std::optional<execution_contract::ExecutionState> ReadExecutionState(const execution::v9::ExecutionState& input);

/** @brief 编码已经建立的共同插件合同，不决定目录准入或实例默认策略。 */
void WritePublication(const PluginDefinition& publication, common::v9::PluginPublication* output);
void WriteAdvertisement(const PluginAdvertisement& advertisement, common::v9::PluginAdvertisement* output);
void WriteInstanceAdvertisement(
    const PluginInstanceAdvertisement& instance, common::v9::PluginInstanceAdvertisement* output
);
std::optional<PluginDefinition> ReadPublication(const common::v9::PluginPublication& input, std::string& error);
std::optional<PluginAdvertisement> ReadAdvertisement(const common::v9::PluginAdvertisement& input, std::string& error);
std::optional<PluginInstanceAdvertisement> ReadInstanceAdvertisement(
    const common::v9::PluginInstanceAdvertisement& input, std::string& error
);

void WriteAuthorization(
    const execution_contract::ExecutionAuthorization& authorization, std::string_view receiver,
    task::v9::AuthorizeExecutionRequest* output
);
std::optional<execution_contract::ExecutionAuthorization> ReadAuthorization(
    const task::v9::AuthorizeExecutionRequest& input, std::size_t maxBytes, std::string& error
);
/** @brief 流握手只编码执行元数据；不复制正文，不携带生产者引用。 */
void WriteStreamAuthorization(
    const execution_contract::ExecutionAuthorization& authorization, std::string_view receiver,
    task_stream::v9::BoundTaskHeader* output
);
std::optional<execution_contract::ExecutionAuthorization> ReadStreamAuthorization(
    const task_stream::v9::BoundTaskHeader& input, std::size_t maxBytes, std::string& error
);
void WriteChildMetadata(
    const execution_contract::ChildCallMetadata& metadata, std::string_view receiver,
    task_stream::v9::ChildTaskHeader* output
);
std::optional<execution_contract::ChildCallMetadata> ReadChildMetadata(
    const task_stream::v9::ChildTaskHeader& input, std::size_t maxBytes, std::string& error
);

/** @brief 流交付报告只有真实长度、编码、回执或错误；不构造空正文成功结果。 */
void WriteTaskReport(
    std::string_view requestId, const PluginSelection& selected, const PayloadEncoding& outputEncoding,
    std::string_view localPluginInstanceId, const TaskReport& report, task_stream::v9::DeliveryOutcome* output
);
/** @brief 区分合法远端报告和本地合成的协议拒绝；合法元数据仍不证明正文接管。 */
enum class TaskReportReadStatus
{
    kInvalid,
    kValid
};
TaskReport ReadTaskReport(
    const task_stream::v9::DeliveryOutcome& input, std::string_view requestId, const PluginSelection& selected,
    const PayloadEncoding& outputEncoding, std::size_t maxResultBytes, TaskReportReadStatus* status = nullptr
);

}  // namespace dcp::protocol::v9

#endif  // DCP_TRANSPORT_EXECUTION_CODEC_H

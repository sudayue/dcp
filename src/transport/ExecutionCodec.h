/** @file ExecutionCodec.h
 * @brief 仅供 RPC 适配层使用的 v12 字段转换和边界校验。
 */
#ifndef DCP_TRANSPORT_EXECUTION_CODEC_H
#define DCP_TRANSPORT_EXECUTION_CODEC_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "TaskExecution.h"
#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "contracts/ExecutionState.h"
#include "contracts/PluginContract.h"
#include "plugin_registration_messages.pb.h"
#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "workflow.pb.h"

namespace dcp::protocol::v12 {
/** @brief 显式读写编码标量；未指定或未知线上值拒绝。 */
execution::v12::PayloadEncoding WritePayloadEncoding(PayloadEncoding encoding);
std::optional<PayloadEncoding> ReadPayloadEncoding(execution::v12::PayloadEncoding input);

constexpr std::size_t kMaxDiagnosticBytes = 64 * 1024;
constexpr std::size_t kMaxMessageBytes = 4096;

execution::v12::ExecutionError::Code WriteExecutionCode(execution_contract::ExecutionCode code);
std::optional<execution_contract::ExecutionCode> ReadExecutionCode(execution::v12::ExecutionError::Code code);
/** @brief 编码有限失败事实；成功码或非法事实抛出异常，说明和诊断按既有限额截断。 */
void WriteExecutionError(
    const execution_contract::ExecutionFailure& failure, std::string message, execution::v12::ExecutionError* output
);
/** @brief 校验失败码、事实及长度；非法输入返回 false，不修改输出。 */
bool ReadExecutionError(
    const execution::v12::ExecutionError& input, execution_contract::ExecutionFailure& failure, std::string& message
);
void WriteExecutionState(const execution_contract::ExecutionState& state, execution::v12::ExecutionState* output);
std::optional<execution_contract::ExecutionState> ReadExecutionState(const execution::v12::ExecutionState& input);
/** @brief 仅返回准确任务的合法状态；正常未知清空 error，错误或非法分支写入有界诊断。 */
std::optional<execution_contract::ExecutionState> ReadExecutionStateResponse(
    const execution::v12::ExecutionStateResponse& input, std::string_view taskId, std::string& error
);
/** @brief 校验投递查询的唯一分支；失败均保持可能继续，不从查询错误建立未启动或退出事实。 */
std::optional<task::v12::TaskDeliveryState> ReadTaskDeliveryResponse(
    const task::v12::QueryTaskDeliveryResponse& input, execution_contract::ExecutionFailure& failure,
    std::string& message
);

/** @brief 编码已经建立的共同插件合同，不决定目录准入或实例默认策略。 */
void WriteInstanceAdvertisement(
    const PluginInstanceAdvertisement& instance, common::v12::PluginInstanceAdvertisement* output
);
/** @brief 校验线格式、枚举、计数及实例身份；完整广告领域规则由登记/报告核心入口校验。 */
std::optional<PluginInstanceAdvertisement> ReadInstanceAdvertisement(
    const common::v12::PluginInstanceAdvertisement& input, std::string& error
);

/** @brief 流握手只编码执行元数据；不复制正文，不携带生产者引用。 */
void WriteAssignment(
    const execution_contract::ExecutionAssignment& assignment, std::chrono::steady_clock::time_point deadline,
    task::v12::TaskAssignment* output
);
std::optional<execution_contract::ExecutionAssignment> ReadAssignment(
    const task::v12::TaskAssignment& input, std::size_t maxSize, std::string& error
);
void WriteChildMetadata(
    const dcp::TaskStreamChildRequest& child, std::string_view requester, std::string_view receiver,
    workflow::v12::ChildTaskHeader* output
);
std::optional<dcp::TaskStreamChildRequest> ReadChildMetadata(
    const workflow::v12::ChildTaskHeader& input, std::size_t maxSize, std::chrono::steady_clock::time_point receivedAt,
    std::string& error
);

/** @brief 流交付报告只有真实长度、编码、回执或错误；不构造空正文成功结果。 */
void WriteTaskReport(
    std::string_view requestId, const PluginSelection& selected, const PayloadEncoding& outputEncoding,
    std::string_view localPluginInstanceId, const TaskReport& report, task::v12::DeliveryOutcome* output
);
/** @brief 区分合法远端报告和本地合成的协议拒绝；合法元数据仍不证明正文接管。 */
enum class TaskReportReadStatus
{
    kInvalid,
    kValid
};
TaskReport ReadTaskReport(
    const task::v12::DeliveryOutcome& input, std::string_view requestId, const PluginSelection& selected,
    const PayloadEncoding& outputEncoding, std::size_t maxResultSize, TaskReportReadStatus* status = nullptr
);

}  // namespace dcp::protocol::v12

#endif  // DCP_TRANSPORT_EXECUTION_CODEC_H

/** @file ExecutionCodec.h
 * @brief 仅供 RPC 适配层使用的 字段转换和边界校验。
 */
#ifndef DCP_TRANSPORT_EXECUTION_CODEC_H
#define DCP_TRANSPORT_EXECUTION_CODEC_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "TaskExecution.h"
#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "contracts/ExecutionState.h"
#include "contracts/PluginRegistration.h"
#include "plugin_registration_messages.pb.h"
#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "workflow.pb.h"

namespace dcp::protocol {
/** @brief 显式读写编码标量；未指定或未知线上值拒绝。 */
dcp::execution::PayloadEncoding WritePayloadEncoding(PayloadEncoding encoding);
std::optional<PayloadEncoding> ReadPayloadEncoding(dcp::execution::PayloadEncoding input);

constexpr std::size_t kMaxDiagnosticBytes = 64 * 1024;
constexpr std::size_t kMaxMessageBytes = 4096;

dcp::execution::ExecutionError::Code WriteExecutionCode(execution_contract::ExecutionCode code);
std::optional<execution_contract::ExecutionCode> ReadExecutionCode(dcp::execution::ExecutionError::Code code);
/** @brief 编码有限失败事实；成功码或非法事实抛出异常。
 * message 仅超过 4096 字节时采用 butil 的 UTF-8 尾部截断策略，可额外移除边界非法序列与非字符；
 * 未超限消息原样保留，不执行全局文本清洗。diagnostics 仍按 bytes 截至 64 KiB，保留 NUL 等任意字节。
 */
void WriteExecutionError(
    const execution_contract::ExecutionFailure& failure, std::string message, dcp::execution::ExecutionError* output
);
/** @brief 校验失败码、事实及长度；非法输入返回 false，不修改输出。 */
bool ReadExecutionError(
    const dcp::execution::ExecutionError& input, execution_contract::ExecutionFailure& failure, std::string& message
);
void WriteExecutionState(const execution_contract::ExecutionState& state, dcp::execution::ExecutionState* output);
std::optional<execution_contract::ExecutionState> ReadExecutionState(const dcp::execution::ExecutionState& input);
/** @brief 合法状态、正常未知和本地诊断分别表达；仅 unknown=true 属于正常未知。 */
using ExecutionStateReadResult = std::variant<execution_contract::ExecutionState, std::monostate, std::string>;
ExecutionStateReadResult ReadExecutionStateResponse(
    const dcp::execution::ExecutionStateResponse& input, std::string_view taskId
);
/** @brief 查询状态或失败报告；报告分支只含失败且始终保持 kMayContinue，不证明未启动或退出。 */
using TaskDeliveryReadResult = std::variant<dcp::task::TaskDeliveryState, TaskReport>;
TaskDeliveryReadResult ReadTaskDeliveryResponse(const dcp::task::QueryTaskDeliveryResponse& input);

/** @brief 编码已经建立的共同插件合同，不决定目录准入或实例默认策略。 */
void WriteInstanceAdvertisement(
    const PluginInstanceAdvertisement& instance, dcp::common::PluginInstanceAdvertisement* output
);
/** @brief 校验线格式、枚举、计数及实例身份；完整广告领域规则由登记/报告核心入口校验。 */
std::optional<PluginInstanceAdvertisement> ReadInstanceAdvertisement(
    const dcp::common::PluginInstanceAdvertisement& input, std::string& error
);

/** @brief 流握手只编码执行元数据；不复制正文，不携带生产者引用。 */
void WriteAssignment(
    const execution_contract::ExecutionAssignment& assignment, std::chrono::steady_clock::time_point deadline,
    dcp::task::TaskAssignment* output
);
std::optional<execution_contract::ExecutionAssignment> ReadAssignment(
    const dcp::task::TaskAssignment& input, std::string& error
);
void WriteChildMetadata(
    const dcp::TaskStreamChildRequest& child, std::string_view requester, std::string_view receiver,
    dcp::workflow::ChildTaskHeader* output
);
std::optional<dcp::TaskStreamChildRequest> ReadChildMetadata(
    const dcp::workflow::ChildTaskHeader& input, std::chrono::steady_clock::time_point receivedAt, std::string& error
);

/** @brief 编码已冻结的子调用合同；调用方确认剩余毫秒为正，不在此采样时钟或重扫合同。 */
void WriteSelectedOperation(
    const TaskStreamContract& contract, std::uint64_t remainingTimeout, dcp::workflow::SelectedOperation* output
);
/** @brief 解码子调用所选合同并核对原请求；失败保留可能继续事实，不证明未启动。
 * startedAt/receivedAt 由调用边界采样，requestedTimeout 为实际发出的毫秒窗口。
 * 返回合同只收紧原期限；会话阶段及并发提交仍由流自身在锁内复核。
 */
std::variant<TaskStreamContract, TaskReport> ReadSelectedOperation(
    const dcp::workflow::SelectedOperation& selected, const TaskStreamChildRequest& child,
    std::chrono::steady_clock::time_point startedAt, std::chrono::steady_clock::time_point receivedAt,
    std::uint64_t requestedTimeout
);

/** @brief 转换已经确认的交付元数据，不复制正文或重扫回执。
 * 成功报告由流精确校对冻结合同，确认恢复沿用同一报告；未知编码仍在枚举转换时拒绝。
 * 成功与失败说明共用 WriteExecutionError 的超限尾部截断规则，不清洗未超限消息或正文。
 */
void WriteTaskReport(std::string_view requestId, const TaskReport& report, dcp::task::DeliveryOutcome* output);
/** @brief 合法远端报告（含远端失败）或本地解码诊断；诊断不能被确认成完整接管。 */
using TaskReportReadResult = std::variant<TaskReport, std::string>;
/** @brief 解码实际报告及其关联，未知编码始终拒绝。
 * expectedOutputEncoding 缺失时，由接纳报告的权威账本在同步边界核对固定输出编码。
 */
TaskReportReadResult ReadTaskReport(
    const dcp::task::DeliveryOutcome& input, std::string_view requestId, const PluginSelection& selected,
    std::optional<PayloadEncoding> expectedOutputEncoding
);

}  // namespace dcp::protocol

#endif  // DCP_TRANSPORT_EXECUTION_CODEC_H

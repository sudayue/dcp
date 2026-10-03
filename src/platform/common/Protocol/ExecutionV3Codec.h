/** @file ExecutionV3Codec.h
 * @brief 仅供 RPC 适配层使用的 v3 字段转换和边界校验。
 */
#ifndef DCP_COMMON_PROTOCOL_EXECUTION_V3_CODEC_H
#define DCP_COMMON_PROTOCOL_EXECUTION_V3_CODEC_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "common/Execution/ExecutionContract.h"
#include "common/Plugin/PluginDescriptor.h"
#include "common_v3.pb.h"
#include "execution_v3.pb.h"

namespace dcp::protocol {

constexpr std::uint32_t kExecutionProtocolVersion = 3;
constexpr std::size_t kMaxDiagnosticBytes = 64 * 1024;
constexpr std::size_t kMaxMessageBytes = 4096;

/** @brief 写入已校验的插件描述；调用方保有描述，生成消息拥有自己的字段。 */
void WriteDescriptor(const PluginDescriptor& descriptor, common::v3::PluginDescriptor* output);
/** @brief 将外部描述校验并转换为值；未知来源、编码或容量返回空及中文错误。 */
std::optional<PluginDescriptor> ReadDescriptor(const common::v3::PluginDescriptor& input, std::string& error);
/** @brief 移交业务字节并写入精确执行元数据；expectedInstanceId 是本跳目标实例。 */
void WriteInvocation(execution_contract::ExecutionInvocation invocation, std::string_view expectedInstanceId,
                     execution::v3::ExecuteRequest* output);
/** @brief 校验 v3 输入并拥有字节副本；实际实例是否相同由对应 RPC 服务检查。 */
std::optional<execution_contract::ExecutionInvocation> ReadInvocation(const execution::v3::ExecuteRequest& input,
                                                                      std::size_t maxInputBytes, std::string& error);
/**
 * @brief 写入互斥结果或错误，并保留下游已建立的实际实现回执。
 * @note 无回执的本地执行器结果由本进程身份补全；错误消息和诊断均有独立大小上限。
 */
void WriteOutcome(std::string_view requestId, const PluginSelection& selected, const PayloadSchema& outputSchema,
                  std::string_view localPluginInstanceId, execution_contract::ExecutionOutcome outcome,
                  execution::v3::ExecuteResponse* output);
/**
 * @brief 校验响应关联、精确实现、输出 schema、实例和预算后移交结果字节。
 * @note 无法确认的响应成为失败并标记 execution_may_continue，不自动重发。
 */
execution_contract::ExecutionOutcome ReadOutcome(execution::v3::ExecuteResponse input, std::string_view requestId,
                                                 const PluginSelection& selected, const PayloadSchema& outputSchema,
                                                 std::size_t maxResultBytes);

}  // namespace dcp::protocol

#endif  // DCP_COMMON_PROTOCOL_EXECUTION_V3_CODEC_H

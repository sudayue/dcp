/** @file ExecutionCall.h
 * @brief 精确调用、正式输入、绑定、授权与逻辑子请求值。
 */
#ifndef DCP_CONTRACTS_EXECUTION_CALL_H
#define DCP_CONTRACTS_EXECUTION_CALL_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "ExecutionOutcome.h"
#include "PluginContract.h"

namespace dcp::execution_contract {
/** @brief 已由平台适配层校验的单次业务执行输入。 */
struct ExecutionRequest
{
    std::string requestId;
    std::string operation;
    PayloadEncoding inputEncoding = PayloadEncoding::kUnspecified;
    std::string inputData;
    ExecutionRequest() = default;
    ExecutionRequest(ExecutionRequest&&) noexcept = default;
    ExecutionRequest& operator=(ExecutionRequest&&) noexcept = default;
    ExecutionRequest(const ExecutionRequest&) = delete;
    ExecutionRequest& operator=(const ExecutionRequest&) = delete;
    /** @brief 接管原始输入字节；编码在绑定或执行边界校验，零字节是合法正文。 */
    ExecutionRequest(std::string requestId, std::string operation, PayloadEncoding inputEncoding, std::string inputData)
        : requestId(std::move(requestId))
        , operation(std::move(operation))
        , inputEncoding(inputEncoding)
        , inputData(std::move(inputData))
    {
    }
};

/** @brief 未绑定的业务调用；不表达执行实例或父任务权限。 */
struct ExecutionCall
{
    PluginRelease target;
    ExecutionRequest request;
    std::uint64_t remainingTimeout = 120000;       ///< 剩余调用期限，毫秒。
    std::size_t maxResultSize = 64 * 1024 * 1024;  ///< 成功正文上限，字节。
};
/** @brief 控制端冻结的完整执行绑定；线上请求必须包含全部身份。 */
struct ExecutionBinding
{
    std::string taskId;
    std::string rootTaskId;
    std::string controlInstanceId;
    std::string nodeInstanceId;
    std::string pluginInstanceId;
};
struct BoundExecution
{
    PluginRelease target;
    ExecutionRequest request;
    std::uint64_t remainingTimeout = 120000;       ///< 剩余调用期限，毫秒。
    std::size_t maxResultSize = 64 * 1024 * 1024;  ///< 成功正文上限，字节。
    ExecutionBinding binding;
    std::string requesterInstanceId;
};
/** @brief 执行确认仅传绑定、合同和长度，不拥有或伪造零字节输入载荷。 */
struct ExecutionAuthorization
{
    PluginSelection selection;
    ExecutionBinding binding;
    std::string requestId;
    std::uint64_t remainingTimeout = 0;  ///< 剩余调用期限，毫秒。
    std::size_t maxResultSize = 0;       ///< 成功正文上限，字节。
    std::size_t inputSize = 0;           ///< 完整输入正文长度，字节。
    std::string requesterInstanceId;
    PayloadEncoding inputEncoding = PayloadEncoding::kUnspecified;
};

/** @brief 调用的冻结合同、关联及正文长度，不包含输入或执行实例。 */
struct CallMetadata
{
    PluginSelection selection;
    std::string requestId;
    std::size_t inputSize = 0;           ///< 完整输入正文长度，字节。
    std::uint64_t remainingTimeout = 0;  ///< 剩余调用期限，毫秒。
    std::size_t maxResultSize = 0;       ///< 成功正文上限，字节。
    PayloadEncoding inputEncoding = PayloadEncoding::kUnspecified;
};
/** @brief 子调用待选择请求；输入编码可以不指定，不能冒充冻结调用。 */
struct ChildRequestMetadata
{
    PluginOperationRef operation;
    std::string requestId;
    std::size_t inputSize = 0;
    std::uint64_t remainingTimeout = 0;  ///< 毫秒。
    std::size_t maxResultSize = 0;       ///< 字节。
    std::optional<PayloadEncoding> inputEncoding;
};
/** @brief 子任务申请的父来源；具体执行绑定由控制端选择后建立。 */
struct ChildCallMetadata
{
    ChildRequestMetadata call;
    std::string callerTaskId;
    std::string expectedNodeInstanceId;
    std::string requesterInstanceId;
    std::string callerPluginInstanceId;
    std::string expectedControlInstanceId;
};

/** @brief 成功时缩短本跳剩余期限；本机插件端同时领取 scope 的一次执行权。 */
using TaskExecutionAuthorizer = std::function<std::optional<ExecutionOutcome>(ExecutionAuthorization&)>;

}  // namespace dcp::execution_contract

#endif  // DCP_CONTRACTS_EXECUTION_CALL_H

/** @file ExecutionCall.h
 * @brief 正式业务输入、首次任务下发与已有任务引用。
 */
#ifndef DCP_CONTRACTS_EXECUTION_CALL_H
#define DCP_CONTRACTS_EXECUTION_CALL_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "PluginContract.h"

namespace dcp::execution_contract {
/** @brief 已由平台适配层校验的单次业务执行输入。 */
struct ExecutionRequest
{
    std::string requestId;
    std::string operation;
    std::string inputData;
    ExecutionRequest() = default;
    ExecutionRequest(ExecutionRequest&&) noexcept = default;
    ExecutionRequest& operator=(ExecutionRequest&&) noexcept = default;
    ExecutionRequest(const ExecutionRequest&) = delete;
    ExecutionRequest& operator=(const ExecutionRequest&) = delete;
    /** @brief 接管原始输入字节；编码在绑定或执行边界校验，零字节是合法正文。 */
    ExecutionRequest(std::string requestId, std::string operation, std::string inputData)
        : requestId(std::move(requestId))
        , operation(std::move(operation))
        , inputData(std::move(inputData))
    {
    }
};

/** @brief 控制端冻结的完整执行绑定；首次任务下发包含全部身份。 */
struct ExecutionBinding
{
    std::string taskId;
    std::string rootTaskId;
    std::string controlInstanceId;
    std::string nodeInstanceId;
    std::string pluginInstanceId;
};
/** @brief 首次任务下发的冻结描述；本地期限与正文由所属进程的拥有型任务维护。 */
struct ExecutionAssignment
{
    PluginSelection selection;
    ExecutionBinding binding;
    std::string requestId;
    std::size_t inputSize = 0;      ///< 完整输入正文长度，字节。
    std::size_t maxResultSize = 0;  ///< 本任务冻结的成功正文上限，字节。
};

/** @brief 已建立任务的准确引用；节点与插件实例身份共同隔离进程代次。 */
struct ExecutionReference
{
    std::string taskId;
    std::string pluginInstanceId;
    std::string nodeInstanceId;
};

}  // namespace dcp::execution_contract

#endif  // DCP_CONTRACTS_EXECUTION_CALL_H

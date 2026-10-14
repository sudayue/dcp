#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_JSON_INPUT_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_JSON_INPUT_H

#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "contracts/ExecutionContract.h"
#include "plugins/framework/PluginExecutionContext.h"

namespace dcp::plugin {
/** @brief 一次有界解析的 JSON 值及其保守 DOM 预留；调用者继续计入同时存活的工作预算。 */
struct ParsedJsonInput
{
    nlohmann::json value;
    std::size_t reservedBytes = 0;
};

/** @brief 输入边界失败，携带可直接转换为执行失败的原因；不依赖具体算法异常。 */
class JsonInputError final : public std::runtime_error
{
public:
    JsonInputError(execution_contract::ExecutionCode code, const std::string& message);
    const execution_contract::ExecutionCode code;
};

/** @brief SAX 预留后只构建一次 DOM，拒绝超过 64 层的输入并在两次解析中检查取消和截止。
 * @param input 调用期间借用的完整 JSON 原文，不包括正文自身的容量。
 * @param maxDomBytes 本次 DOM 可使用的剩余工作额度，单位字节。
 * @param context 借用执行期限和停止查询，不保存至返回之后。
 * @return 拥有的 JSON 及 DOM 预留；不限制根节点类型或业务字段。
 * @throws JsonInputError 语法、容量、取消、期限或内存分配失败。
 */
ParsedJsonInput ParseJsonInput(std::string_view input, std::size_t maxDomBytes, const PluginExecutionContext& context);
}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_EXECUTION_JSON_INPUT_H

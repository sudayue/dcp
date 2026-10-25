#ifndef DCP_PLUGINS_FRAMEWORK_INPUT_JSON_INPUT_H
#define DCP_PLUGINS_FRAMEWORK_INPUT_JSON_INPUT_H

#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "contracts/ExecutionOutcome.h"
#include "plugins/framework/api/PluginExecutionContext.h"

namespace dcp::plugin {
/** @brief 输入边界失败，携带可直接转换为执行失败的原因；不依赖具体算法异常。 */
class JsonInputError final : public std::runtime_error
{
public:
    JsonInputError(execution_contract::ExecutionCode code, const std::string& message);
    const execution_contract::ExecutionCode code;
};

/** @brief 一次解析 JSON，拒绝超过 64 层的输入，并周期检查取消和截止。
 * @param input 调用期间借用的完整 JSON 原文，不包括正文自身的容量。
 * @param context 借用执行期限和停止查询，不保存至返回之后。
 * @return 拥有的 JSON 值；不限制根节点类型或业务字段。
 * @throws JsonInputError 语法、深度、取消、期限或内存分配失败。
 */
nlohmann::json ParseJsonInput(std::string_view input, const PluginExecutionContext& context);
}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_INPUT_JSON_INPUT_H

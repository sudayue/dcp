#ifndef DCP_PLUGINS_MODEL_MODEL_CONTRACT_H
#define DCP_PLUGINS_MODEL_MODEL_CONTRACT_H

#include <cstdint>
#include <string>
#include <string_view>

#include "contracts/PluginContract.h"

namespace dcp::plugin {
inline constexpr std::string_view kModelOperation = "model.invoke";
/** @brief Model 输入和成功输出共用的 JSON 值合同；不参与包格式、ABI 或运行生命周期。 */
inline execution_contract::PayloadEncoding ModelEncoding()
{
    return execution_contract::PayloadEncoding::kJson;
}
}  // namespace dcp::plugin
#endif

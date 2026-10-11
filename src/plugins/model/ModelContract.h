#ifndef DCP_PLUGINS_MODEL_MODEL_CONTRACT_H
#define DCP_PLUGINS_MODEL_MODEL_CONTRACT_H

#include <cstdint>
#include <string>
#include <string_view>

#include "contracts/PluginContract.h"

namespace dcp::plugin {
inline constexpr std::string_view kModelOperation = "model.invoke";
inline constexpr std::string_view kModelSchema = "model.json";
inline constexpr std::uint32_t kModelSchemaVersion = 1;
/** @brief Model 输入和成功输出共用的 JSON 值合同；不参与包格式、ABI 或运行生命周期。 */
inline PayloadSchema ModelPayloadSchema()
{
    return {std::string(kModelSchema), kModelSchemaVersion, execution_contract::PayloadEncoding::kJson};
}
}  // namespace dcp::plugin
#endif

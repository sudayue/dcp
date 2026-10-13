/** @brief 完整JSON请求适配；解析后交付拥有的声学业务值。 */
#ifndef DCP_ACOUSTIC_PLUGIN_CODEC_CALCULATION_JSON_H
#define DCP_ACOUSTIC_PLUGIN_CODEC_CALCULATION_JSON_H

#include <string_view>
#include <variant>

#include "CalculationRequest.h"
#include "acoustic/Acoustic.h"
#include "acoustic_plugin/AcousticPlugin.h"
#include "acoustic_protocol/AcousticProtocol.h"

namespace dcp::acoustic_plugin {
/** @brief 严格检查字段、单位值和求解支持矩阵；不读文件、不启动任务。 */
std::variant<CalculationRequest, acoustic::InputFailure> DecodeCalculationRequest(std::string_view bytes);
}  // namespace dcp::acoustic_plugin
#endif

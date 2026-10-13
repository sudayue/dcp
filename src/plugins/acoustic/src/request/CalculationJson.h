#ifndef DCP_ACOUSTIC_PLUGIN_CODEC_CALCULATION_JSON_H
#define DCP_ACOUSTIC_PLUGIN_CODEC_CALCULATION_JSON_H

#include <string_view>
#include <variant>

#include "AcousticInput.h"

namespace dcp::acoustic_plugin {
/** @brief 正式plan+task根正文适配；失败不返回部分工况，不读取文件或启动任务。 */
std::variant<AcousticInput, acoustic::InputFailure> DecodeCalculationRequest(std::string_view bytes);
}  // namespace dcp::acoustic_plugin
#endif  // DCP_ACOUSTIC_PLUGIN_CODEC_CALCULATION_JSON_H

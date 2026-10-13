#ifndef DCP_ACOUSTIC_PLUGIN_CALCULATION_REQUEST_H
#define DCP_ACOUSTIC_PLUGIN_CALCULATION_REQUEST_H

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "CalculationParameters.h"
#include "calculation/EnvironmentOptions.h"

namespace dcp::acoustic_plugin {
/** @brief 公共请求只选择服务端数据集身份与记录，不接纳文件路径或变量名。 */
struct DatasetChoice
{
    std::string datasetId;
    std::size_t timeIndex = 0;
};
struct CalculationRequest
{
    CalculationParameters calculation;
    DatasetChoice soundSpeed;
    DatasetChoice bathymetry;
    std::vector<double> bottomRange;  ///< 单位：m。
    std::vector<acoustic::BottomMaterial> bottomMaterials;
    std::optional<acoustic::SoundSpeedObservation> observation;
};
}  // namespace dcp::acoustic_plugin
#endif

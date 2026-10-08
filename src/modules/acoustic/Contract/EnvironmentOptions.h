#ifndef DCP_ACOUSTIC_ENVIRONMENT_OPTIONS_H
#define DCP_ACOUSTIC_ENVIRONMENT_OPTIONS_H

#include <optional>
#include <vector>

#include "MediumTypes.h"
#include "environment/Contract/DatasetSelection.h"

namespace dcp::acoustic {
/** @brief 观测修正；深度严格递增，rangeScaleM 单位为米，beta 无量纲。 */
struct SoundSpeedObservation
{
    std::vector<double> depthM;
    std::vector<double> speedMps;
    double rangeScaleM = 0.0;
    double beta = 1.0;
};
/** @brief 声速固定为 DirectSoundSpeed，地形固定为 GEBCO；不从文件名推断布局。 */
struct EnvironmentOptions
{
    environment::DatasetSelection soundSpeed;
    environment::DatasetSelection bathymetry;
    std::vector<double> bottomRangeM;
    std::vector<BottomMaterial> bottomMaterials;
    std::optional<SoundSpeedObservation> observation;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_ENVIRONMENT_OPTIONS_H

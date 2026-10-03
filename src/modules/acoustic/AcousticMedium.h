#ifndef DCP_ACOUSTIC_ACOUSTIC_MEDIUM_H
#define DCP_ACOUSTIC_ACOUSTIC_MEDIUM_H

#include <vector>

#include "dcp/acoustic/EnvironmentOptions.h"

namespace dcp::acoustic {
/** @brief 自有声速场；空距离轴表示一维剖面，否则 speedMps 按深度主序排列。 */
struct SoundSpeedField
{
    std::vector<double> rangeM;
    std::vector<double> depthM;
    std::vector<double> speedMps;
};
/** @brief 水深剖面；空距离轴与一个水深值表示常量水深。 */
struct WaterDepthProfile
{
    std::vector<double> rangeM;
    std::vector<double> waterDepthM;
};
/** @brief 自有物理介质；底质轴为空且一个材料表示常量，否则与地形采样轴对应。 */
struct AcousticMedium
{
    SoundSpeedField soundSpeed;
    WaterDepthProfile bathymetry;
    std::vector<double> bottomRangeM;
    std::vector<BottomMaterial> bottomMaterials;
};
}  // namespace dcp::acoustic
#endif  // DCP_ACOUSTIC_ACOUSTIC_MEDIUM_H

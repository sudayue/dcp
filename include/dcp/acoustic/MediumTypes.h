#ifndef DCP_ACOUSTIC_MEDIUM_TYPES_H
#define DCP_ACOUSTIC_MEDIUM_TYPES_H

namespace dcp::acoustic {
/** @brief 显式半空间材料，衰减单位 dB/波长，密度单位 g/cm³；零值不表示默认材料。 */
struct BottomMaterial
{
    double compressionalSpeedMps = 0.0;
    double compressionalAttenuationDbPerWavelength = 0.0;
    double shearSpeedMps = 0.0;
    double shearAttenuationDbPerWavelength = 0.0;
    double densityGPerCm3 = 0.0;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_MEDIUM_TYPES_H

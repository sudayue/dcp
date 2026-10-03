#ifndef DCP_ACOUSTIC_ENVIRONMENT_SECTION_H
#define DCP_ACOUSTIC_ENVIRONMENT_SECTION_H

#include <string>
#include <vector>

#include "environment/EnvironmentTypes.h"

namespace dcp::acoustic {
/** @brief 自包含的声学环境；底质轴为空且一个材料表示常量，其他情况为按轴采样的剖面。 */
struct EnvironmentSection
{
    environment::SoundSpeedSection soundSpeed;
    environment::BathymetrySection bathymetry;
    std::vector<double> bottomRangeM;
    std::vector<environment::BottomMaterial> bottomMaterials;
    std::vector<environment::DataSourceRecord> provenance;
    std::string preparationRule = "global.fast.v1";
    std::vector<std::string> warnings;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_ENVIRONMENT_SECTION_H

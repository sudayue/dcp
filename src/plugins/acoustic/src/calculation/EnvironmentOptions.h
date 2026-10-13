#ifndef DCP_ACOUSTIC_PLUGIN_ENVIRONMENT_OPTIONS_H
#define DCP_ACOUSTIC_PLUGIN_ENVIRONMENT_OPTIONS_H

#include <optional>
#include <string>
#include <vector>

#include "acoustic/AcousticTypes.h"
#include "environment/Environment.h"

namespace dcp::acoustic_plugin {
/** @brief 服务器登记的原格式资源；月份来自配置，不复用请求时间记录索引。 */
struct NativeResourceOptions
{
    environment::SoundSpeedLayout soundSpeedLayout = environment::SoundSpeedLayout::kGlobalDepthLatLon;
    std::string resourceRoot;
    std::size_t calendarMonth = 1;
};
/** @brief 明确选择 generic CF 或原格式资源，不从文件名推断布局。 */
struct EnvironmentOptions
{
    environment::DatasetSelection soundSpeed;
    environment::DatasetSelection bathymetry;
    std::optional<NativeResourceOptions> nativeResources;
    std::vector<double> bottomRange;  ///< 单位：m。
    std::vector<acoustic::BottomMaterial> bottomMaterials;
    std::optional<acoustic::SoundSpeedObservation> observation;
};
}  // namespace dcp::acoustic_plugin

#endif  // DCP_ACOUSTIC_PLUGIN_ENVIRONMENT_OPTIONS_H

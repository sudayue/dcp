#ifndef DCP_ACOUSTIC_PLUGIN_CALCULATION_PARAMETERS_H
#define DCP_ACOUSTIC_PLUGIN_CALCULATION_PARAMETERS_H

#include <variant>
#include <vector>

#include "acoustic/AcousticTypes.h"

namespace dcp::acoustic_plugin {
struct SingleSource
{
    double sourceDepth = 0.0;  ///< 单位：m。
};
struct ActSources
{
    double transmitDepth = 0.0;  ///< 单位：m。
    double receiveDepth = 0.0;   ///< 单位：m。
};
struct MixSources
{
    double transmitDepth = 0.0;  ///< 单位：m。
    double receiveDepth = 0.0;   ///< 单位：m。
};
using SourceConfiguration = std::variant<SingleSource, ActSources, MixSources>;
/** @brief 数值请求；距离、深度和步长为米，频率为 Hz，角度为度。
 * @note 方位保留原始顺序和重复值；实际轴按 floor(range/step)+1 个点均分端点。
 */
struct CalculationParameters
{
    double longitude = 0.0;        ///< 单位：度。
    double latitude = 0.0;         ///< 单位：度。
    double frequency = 0.0;        ///< 单位：Hz。
    std::vector<double> bearings;  ///< 单位：度。
    SourceConfiguration sources = SingleSource{};
    double maxRange = 0.0;   ///< 单位：m。
    double rangeStep = 0.0;  ///< 单位：m。
    double depthStep = 0.0;  ///< 单位：m。
    acoustic::SolverParameters solver;
};
}  // namespace dcp::acoustic_plugin

#endif  // DCP_ACOUSTIC_PLUGIN_CALCULATION_PARAMETERS_H

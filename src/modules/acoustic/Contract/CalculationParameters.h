#ifndef DCP_ACOUSTIC_CALCULATION_PARAMETERS_H
#define DCP_ACOUSTIC_CALCULATION_PARAMETERS_H

#include <variant>
#include <vector>

#include "SolverParameters.h"

namespace dcp::acoustic {
/** @brief ACT/MIX 沿用双源逐点 dB 算术平均，方位不反转。 */
enum class CalculationMode
{
    kSingle = 0,
    kAct = 1,
    kMix = 2
};
enum class SourceRole
{
    kSingle = 0,
    kTransmit = 1,
    kReceive = 2
};
struct SingleSource
{
    double sourceDepthM = 0.0;
};
struct ActSources
{
    double transmitDepthM = 0.0;
    double receiveDepthM = 0.0;
};
struct MixSources
{
    double transmitDepthM = 0.0;
    double receiveDepthM = 0.0;
};
using SourceConfiguration = std::variant<SingleSource, ActSources, MixSources>;
/** @brief 数值请求；距离、深度和步长为米，频率为 Hz，角度为度。
 * @note 方位保留原始顺序和重复值；实际轴按 floor(range/step)+1 个点均分端点。
 */
struct CalculationParameters
{
    double longitudeDeg = 0.0;
    double latitudeDeg = 0.0;
    double frequencyHz = 0.0;
    std::vector<double> bearingsDeg;
    SourceConfiguration sources = SingleSource{};
    double maxRangeM = 0.0;
    double rangeStepM = 0.0;
    double depthStepM = 0.0;
    SolverParameters solver;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_CALCULATION_PARAMETERS_H

#ifndef DCP_ACOUSTIC_TL_REQUEST_H
#define DCP_ACOUSTIC_TL_REQUEST_H

#include <vector>

#include "EnvironmentOptions.h"
#include "SolverParameters.h"

namespace dcp::acoustic {
/** @brief ACT/MIX 均沿用原两个声源深度的逐点 dB 算术平均，方位不反转。 */
enum class CalculationMode
{
    kSingle = 0,
    kAct = 1,
    kMix = 2
};
/** @brief 一次 TL 计算；所有距离、深度和步长为米，频率为 Hz，角度为度。
 * @note 单源使用 sourceDepthM；ACT/MIX 使用 transmitDepthM 与 receiveDepthM。
 * 断面按 bearingsDeg 的输入顺序返回，保留重复方位。
 * 实际轴以 floor(range/step)+1 个点均分端点，不能用请求步长代替返回坐标。
 */
struct TlRequest
{
    double longitudeDeg = 0.0;
    double latitudeDeg = 0.0;
    double frequencyHz = 0.0;
    std::vector<double> bearingsDeg;
    CalculationMode mode = CalculationMode::kSingle;
    double sourceDepthM = 0.0;
    double transmitDepthM = 0.0;
    double receiveDepthM = 0.0;
    double maxRangeM = 0.0;
    double rangeStepM = 0.0;
    double depthStepM = 0.0;
    SolverParameters solver;
    EnvironmentOptions environment;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_TL_REQUEST_H

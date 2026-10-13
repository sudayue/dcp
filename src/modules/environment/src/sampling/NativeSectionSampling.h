#ifndef DCP_ENVIRONMENT_NATIVE_SECTION_SAMPLING_H
#define DCP_ENVIRONMENT_NATIVE_SECTION_SAMPLING_H

#include <cstddef>
#include <variant>

#include "environment/Environment.h"

namespace dcp::environment::detail {
struct NativeSamplingShape
{
    std::size_t pointCount = 0;
    double queryDistance = 0.0;    ///< 原 Geo/构造器内部距离，单位 km，保持原运算顺序。
    double labelResolution = 0.0;  ///< 原纬度跨度/count，单位度，标注轴最后一步才转米。
};
/** @brief 原自动构造分支：正北点数、自身分辨率及 Geo 距离调整，不分配数组。 */
std::variant<NativeSamplingShape, EnvironmentReadFailure> ChooseNativeSampling(
    const DatasetInfo& info, double longitude, double latitude, double queryDistance, std::size_t maxSamples
);
/** @brief 沿明确点数/距离采样；调用者在进入前已按全部数组容量取得规划预算。 */
NativeSectionSampling SampleNativeSection(
    const DatasetInfo& info, double longitude, double latitude, double bearing, const NativeSamplingShape& shape
);
/** @brief 不分配数组的完整方向覆盖预检；使用同一原 Geo 正算。 */
bool NativeSectionCovered(
    const DatasetInfo& info, double longitude, double latitude, double bearing, const NativeSamplingShape& shape
);
}  // namespace dcp::environment::detail

#endif  // DCP_ENVIRONMENT_NATIVE_SECTION_SAMPLING_H

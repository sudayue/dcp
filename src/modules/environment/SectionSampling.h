#ifndef DCP_ENVIRONMENT_SECTION_SAMPLING_H
#define DCP_ENVIRONMENT_SECTION_SAMPLING_H

#include <cstddef>
#include <string>
#include <variant>
#include <vector>

#include "DatasetSpec.h"

namespace dcp::environment {
struct GeographicSection
{
    double longitudeDeg = 0.0;
    double latitudeDeg = 0.0;
    double bearingDeg = 0.0;
    double maxRangeM = 0.0;
};
struct DatasetInfo
{
    std::vector<double> longitudeDeg;
    std::vector<double> latitudeDeg;
    std::vector<double> depthM;
    std::size_t timeCount = 1;
    std::string fingerprint;
};
enum class SamplingRule
{
    kNearest,
    kGlobalFast
};
struct GeographicSamples
{
    std::vector<double> rangeM;
    std::vector<std::size_t> longitudeIndices;
    std::vector<std::size_t> latitudeIndices;
};
/** @brief 纯数值采样；GlobalFast 保留旧 span/count 分辨率、圆球正算和 111120 m/度轴标注。
 * @param maxSamples 输出点数上限；超出覆盖或容量返回失败，不钳位到无关位置。
 */
std::variant<GeographicSamples, EnvironmentReadFailure> SampleSection(const DatasetInfo& info,
                                                                      const GeographicSection& section,
                                                                      SamplingRule rule,
                                                                      std::size_t maxSamples = 65536);
}  // namespace dcp::environment

#endif  // DCP_ENVIRONMENT_SECTION_SAMPLING_H

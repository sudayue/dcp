#ifndef DCP_ENVIRONMENT_ENVIRONMENT_TYPES_H
#define DCP_ENVIRONMENT_ENVIRONMENT_TYPES_H

#include <cstddef>
#include <string>
#include <vector>

namespace dcp::environment {
/** @brief 已采样声速；rangeM 可为空表示距离无关，矩阵为深度主序，单位 m/s。 */
struct SoundSpeedSection
{
    std::vector<double> rangeM;
    std::vector<double> depthM;
    std::vector<double> speedMps;
};
/** @brief 已采样地形；轴为空且一个水深值表示常量，坐标与正水深均为米。 */
struct BathymetrySection
{
    std::vector<double> rangeM;
    std::vector<double> waterDepthM;
};
/** @brief 本次读取的数据来源；fingerprint 为读取前后核对的文件标识。 */
struct SourceRecord
{
    std::string datasetId;
    std::string quantity;
    std::string fingerprint;
    std::size_t timeIndex = 0;
};
}  // namespace dcp::environment

#endif  // DCP_ENVIRONMENT_ENVIRONMENT_TYPES_H

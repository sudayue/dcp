#ifndef DCP_ACOUSTIC_ENVIRONMENT_OPTIONS_H
#define DCP_ACOUSTIC_ENVIRONMENT_OPTIONS_H

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace dcp::acoustic {
/** @brief 显式数据布局；不根据路径、文件名或字符串长度选择布局。 */
enum class DatasetLayout
{
    kGebco = 0,
    kDirectSoundSpeed = 1,
    kWoaTemperature = 2,
    kWoaSalinity = 3
};
/** @brief 本地数据源选择。布局约定分别为 m、m/s、摄氏度和实用盐度。
 * @note sp_array 缺少单位属性时按显式 kDirectSoundSpeed 的 m/s 合同解释。
 * 变量名为空时使用该布局的固定变量名；timeIndex 必须为实际记录索引。
 */
struct DatasetOptions
{
    DatasetLayout layout = DatasetLayout::kDirectSoundSpeed;
    std::string path;
    std::string datasetId;
    std::string valueVariable;
    std::string longitudeVariable = "lon";
    std::string latitudeVariable = "lat";
    std::string depthVariable = "depth";
    std::string timeVariable = "time";
    std::size_t timeIndex = 0;
};
/** @brief 数据及输入来源，fingerprint 为读取时的稳定文件标识；观测标志表示实际处理。 */
struct DataSourceRecord
{
    std::string datasetId;
    std::string quantity;
    std::string fingerprint;
    std::size_t timeIndex = 0;
    bool observationsApplied = false;
};
/** @brief 显式半空间材料，衰减单位 dB/波长，密度单位 g/cm³；零值不表示默认材料。 */
struct BottomMaterial
{
    double compressionalSpeedMps = 0.0;
    double compressionalAttenuationDbPerWavelength = 0.0;
    double shearSpeedMps = 0.0;
    double shearAttenuationDbPerWavelength = 0.0;
    double densityGPerCm3 = 0.0;
};
/** @brief 观测修正；depthM 严格递增，rangeScaleM 为已换算为米的有效范围。
 * @note 复现历史 l 输入时在调用侧乘 1000；beta 为无量纲幅度。
 */
struct SoundSpeedObservation
{
    std::vector<double> depthM;
    std::vector<double> speedMps;
    double rangeScaleM = 0.0;
    double beta = 1.0;
};
/** @brief 声速与地形采用独立采样轴。底质可为常量，或与采样地形轴完全一致的剖面。 */
struct EnvironmentOptions
{
    DatasetOptions soundSpeed;
    DatasetOptions bathymetry{DatasetLayout::kGebco, {}, {}, {}, "lon", "lat", "depth", "time", 0};
    std::vector<double> bottomRangeM;
    std::vector<BottomMaterial> bottomMaterials;
    std::optional<SoundSpeedObservation> observation;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_ENVIRONMENT_OPTIONS_H

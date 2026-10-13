#ifndef DCP_ENVIRONMENT_ENVIRONMENT_H
#define DCP_ENVIRONMENT_ENVIRONMENT_H

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace dcp::environment {
/** @brief 自有数据源选择；变量名为空时采用调用方明确的布局约定，timeIndex 为实际记录索引。 */
struct DatasetSelection
{
    std::string path;
    std::string datasetId;
    std::string valueVariable;
    std::string longitudeVariable = "lon";
    std::string latitudeVariable = "lat";
    std::string depthVariable = "depth";
    std::string timeVariable = "time";
    std::size_t timeIndex = 0;
};
/** @brief 环境数据的显式布局，不依赖消费者的枚举类型或编号。 */
enum class DatasetLayout
{
    kGebco,
    kDirectSoundSpeed,
    kWoaTemperature,
    kWoaSalinity
};
enum class EnvironmentReadCode
{
    kInvalidInput,
    kInvalidDataset,
    kOutsideCoverage,
    kIoError,
    kDatasetChanged,
    kCapacity
};
struct EnvironmentReadFailure
{
    EnvironmentReadCode code;
    std::string message;
};
/** @brief 已规范化的变量与物理量选择；不持有 NetCDF 句柄。 */
struct DatasetSpec
{
    DatasetLayout layout;
    DatasetSelection selection;
    std::string quantity;
    std::string valueVariable;
};
/** @brief 校验显式布局并解析其固定变量名；不访问文件。 */
std::variant<DatasetSpec, EnvironmentReadFailure> MakeDatasetSpec(DatasetLayout layout, DatasetSelection options);
/** @brief 已采样声速；range 可为空表示距离无关，矩阵为深度主序，单位 m/s。 */
struct SoundSpeedSection
{
    std::vector<double> range;  ///< 沿断面距离，单位米；空轴表示距离无关。
    std::vector<double> depth;  ///< 正向深度，单位米。
    std::vector<double> speed;  ///< 深度主序声速矩阵，单位 m/s。
};
/** @brief 已采样地形；轴为空且一个水深值表示常量，坐标与正水深均为米。 */
struct BathymetrySection
{
    std::vector<double> range;       ///< 沿断面距离，单位米。
    std::vector<double> waterDepth;  ///< 正向水深，单位米。
};
/** @brief 本次读取的数据来源；fingerprint 为读取前后核对的文件标识。 */
struct SourceRecord
{
    std::string datasetId;
    std::string quantity;
    std::string fingerprint;
    std::size_t timeIndex = 0;
    std::string path;  ///< 实际访问的本地路径；原生月度文件的 timeIndex 为 0。
};
struct GeographicSection
{
    double longitude = 0.0;  ///< 起点经度，单位度。
    double latitude = 0.0;   ///< 起点纬度，单位度。
    double bearing = 0.0;    ///< 正北起顺时针方位，单位度。
    double maxRange = 0.0;   ///< 查询距离上限，单位米。
};
struct DatasetInfo
{
    std::vector<double> longitude;  ///< 经度坐标轴，单位度。
    std::vector<double> latitude;   ///< 纬度坐标轴，单位度。
    std::vector<double> depth;      ///< 正向深度坐标轴，单位米。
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
    std::vector<double> range;  ///< 沿断面标注距离，单位米。
    std::vector<std::size_t> longitudeIndices;
    std::vector<std::size_t> latitudeIndices;
};
/** @brief 纯数值采样；GlobalFast 保留旧 span/count 分辨率、圆球正算和 111120
 * m/度轴标注；按实际/标注步长保证请求距离覆盖。
 * @param maxSamples 输出点数上限；超出覆盖或容量返回失败，不钳位到无关位置。
 */
std::variant<GeographicSamples, EnvironmentReadFailure> SampleSection(
    const DatasetInfo& info, const GeographicSection& section, SamplingRule rule, std::size_t maxSamples = 65536
);
struct ElevationSection
{
    std::vector<double> range;      ///< 沿断面距离，单位米。
    std::vector<double> elevation;  ///< 原始高程，单位米；海底为负值。
};
struct TemperatureSection
{
    std::vector<double> range;        ///< 沿断面距离，单位米。
    std::vector<double> depth;        ///< 正向深度，单位米。
    std::vector<double> temperature;  ///< 深度主序温度矩阵，单位摄氏度。
};
struct SalinitySection
{
    std::vector<double> range;              ///< 沿断面距离，单位米。
    std::vector<double> depth;              ///< 正向深度，单位米。
    std::vector<double> practicalSalinity;  ///< 深度主序实用盐度矩阵，无量纲。
};
using EnvironmentField = std::variant<ElevationSection, SoundSpeedSection, TemperatureSection, SalinitySection>;
struct EnvironmentReadResult
{
    EnvironmentField field;
    SourceRecord provenance;
};
struct EnvironmentReaderOptions
{
    std::size_t maxCacheEntries = 8;
    std::size_t maxCacheSize = 8 * 1024 * 1024;  ///< 元数据缓存容量上限，单位字节。
    std::size_t maxSamples = 65536;
    std::size_t maxValues = 2 * 1024 * 1024;
};
/** @brief 原文件的显式声速布局；不复用 generic CF 缩放及缺测政策。 */
enum class SoundSpeedLayout
{
    kGlobalDepthLatLon,
    kRegionalDepthLatLon
};
/** @brief 一个工况的全部已确认方位；月来自原文件选择，不是时间记录索引。 */
struct SectionEnvironmentRequest
{
    DatasetSelection soundSpeed;
    DatasetSelection bathymetry;
    SoundSpeedLayout soundSpeedLayout = SoundSpeedLayout::kGlobalDepthLatLon;
    std::string resourceRoot;       ///< 对应原 Data 根，包含 sp_N.nc 及 SedimetData 三资源家族。
    double longitude = 0.0;         ///< 工况起点经度，单位度。
    double latitude = 0.0;          ///< 工况起点纬度，单位度。
    double queryRange = 0.0;        ///< 原完整查询距离，单位米；调用者已包含 CalRange+1km。
    std::vector<double> bearings;   ///< 正北顺时针方位，单位度；重复方位保持独立索引。
    double frequency = 1000.0;      ///< 原 ALPHA 最近频档选择值，单位 Hz，不做物理参数转换。
    std::size_t calendarMonth = 1;  ///< 原月度资源月份，范围 1..12。
};
/** @brief 原采样完整小型计划；负索引表示原数据覆盖外，不能转换成无符号后钳位。 */
struct NativeSectionSampling
{
    std::vector<double> labelRange;       ///< 原物理标注距离轴，单位米。
    std::vector<double> geographicRange;  ///< 原 Geo 正算距离轴，单位米。
    std::vector<double> longitude;        ///< 完整采样经度，单位度。
    std::vector<double> latitude;         ///< 完整采样纬度，单位度。
    std::vector<std::ptrdiff_t> longitudeIndices;
    std::vector<std::ptrdiff_t> latitudeIndices;
    double geographicDistance = 0.0;  ///< 原构造器调整或显式借用的距离，单位米。
};
struct SectionEnvironmentPlan
{
    NativeSectionSampling soundSpeed;
    NativeSectionSampling bathymetry;
    NativeSectionSampling compressionalSpeed;
    NativeSectionSampling attenuation;
    NativeSectionSampling density;
    std::size_t soundDepthCount = 0;
    double maximumSoundDepth = 0.0;  ///< 所选完整 SSP 深度轴末值，单位米。
};
/** @brief 三个原 float 材料数组；NaN 原样保留，物理默认由后续准备层处理。 */
struct MaterialSection
{
    std::vector<double> range;              ///< 与地形一致的原标注距离轴，单位米。
    std::vector<float> compressionalSpeed;  ///< SSS 原值，单位 m/s。
    std::vector<float> attenuation;  ///< ALPHA 原值，按原文件口径；不在读取层进行衰减换算。
    std::vector<float> density;      ///< SD 原值，单位 g/cm3。
};
struct EnvironmentSection
{
    SoundSpeedSection soundSpeed;
    std::vector<std::size_t> validSoundDepthCounts;  ///< 每列原首缺测索引；无缺测时为完整深度数。
    BathymetrySection bathymetry;  ///< 原正水深及大于 -10m 高程归零，后续不得重复 abs。
    MaterialSection materials;
};
/** @brief 完整工况的冻结选择与读取资源；不拥有角色、物理默认、计算或 RPC。
 * @note 构造成功时已完成全部方向来源预检；仅按 directionIndex 惰性读取一个方向数组。
 *       会话独立拥有文件、只读元数据与计划，不借用 Reader 生命周期。
 */
class SectionEnvironmentSession final
{
public:
    SectionEnvironmentSession(SectionEnvironmentSession&&) noexcept;
    SectionEnvironmentSession& operator=(SectionEnvironmentSession&&) noexcept;
    ~SectionEnvironmentSession();
    SectionEnvironmentSession(const SectionEnvironmentSession&) = delete;
    SectionEnvironmentSession& operator=(const SectionEnvironmentSession&) = delete;
    /** @brief 已冻结小型资源的计费容量，单位字节；包含仍保活的缓存元数据。 */
    std::size_t PlanningSize() const noexcept;
    std::size_t SectionCount() const noexcept;
    /** @brief 借用已冻结索引的原完整计划；索引错误返回 nullptr，借用不越过会话。 */
    const SectionEnvironmentPlan* Plan(std::size_t directionIndex) const noexcept;
    std::variant<EnvironmentSection, EnvironmentReadFailure> ReadSection(std::size_t directionIndex) const;
    /** @brief 唯一身份复核入口；冻结选择资源或实际数据变化均返回 DatasetChanged。 */
    std::optional<EnvironmentReadFailure> VerifySources() const;
    /** @brief 仅实际数组来源；区域参与预检后回退时不会伪报为实际声速来源。 */
    const std::vector<SourceRecord>& Sources() const noexcept;
    /** @brief 本次选择期间冻结的资源，含区域预检及已存在的潜在全球回退文件。 */
    const std::vector<SourceRecord>& FrozenSources() const noexcept;

private:
    friend class EnvironmentReader;
    struct Impl;
    explicit SectionEnvironmentSession(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};
/** @brief 本地只读数据边界；跨对象串行化 NetCDF C API，缓存仅保存有界元数据。
 * @note 缺测返回 NaN，由声学准备层决定合法填补；不加载整个地形或三维数据场。
 */
class EnvironmentReader
{
public:
    explicit EnvironmentReader(EnvironmentReaderOptions options = {});
    ~EnvironmentReader();
    EnvironmentReader(const EnvironmentReader&) = delete;
    EnvironmentReader& operator=(const EnvironmentReader&) = delete;
    std::variant<DatasetInfo, EnvironmentReadFailure> Inspect(const DatasetSpec& spec);
    std::variant<EnvironmentReadResult, EnvironmentReadFailure> ReadSection(
        const DatasetSpec& spec, const GeographicSection& section, SamplingRule rule = SamplingRule::kNearest
    );
    /** @brief 原格式组合入口；全方向预检、整组来源选择和规划预算检查成功后返回有效会话。
     * @param maxPlanningSize 规划资源容量上限，单位字节；在元数据/采样数组分配前计费。
     */
    std::variant<SectionEnvironmentSession, EnvironmentReadFailure> OpenSections(
        const SectionEnvironmentRequest& request, std::size_t maxPlanningSize = 16 * 1024 * 1024
    );

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp::environment

#endif  // DCP_ENVIRONMENT_ENVIRONMENT_H

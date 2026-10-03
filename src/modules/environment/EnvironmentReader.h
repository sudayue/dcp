#ifndef DCP_ENVIRONMENT_ENVIRONMENT_READER_H
#define DCP_ENVIRONMENT_ENVIRONMENT_READER_H

#include <memory>
#include <variant>
#include <vector>

#include "EnvironmentTypes.h"
#include "SectionSampling.h"

namespace dcp::environment {
struct ElevationSection
{
    std::vector<double> rangeM;
    std::vector<double> elevationM;
};
struct TemperatureSection
{
    std::vector<double> rangeM;
    std::vector<double> depthM;
    std::vector<double> temperatureC;
};
struct SalinitySection
{
    std::vector<double> rangeM;
    std::vector<double> depthM;
    std::vector<double> practicalSalinity;
};
using EnvironmentField = std::variant<ElevationSection, SoundSpeedSection, TemperatureSection, SalinitySection>;
struct EnvironmentReadResult
{
    EnvironmentField field;
    DataSourceRecord provenance;
};
struct EnvironmentReaderOptions
{
    std::size_t maxCacheEntries = 8;
    std::size_t maxCacheBytes = 8 * 1024 * 1024;
    std::size_t maxSamples = 65536;
    std::size_t maxValues = 2 * 1024 * 1024;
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
    std::variant<EnvironmentReadResult, EnvironmentReadFailure> ReadSection(const DatasetSpec& spec,
                                                                            const GeographicSection& section,
                                                                            SamplingRule rule = SamplingRule::kNearest);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp::environment

#endif  // DCP_ENVIRONMENT_ENVIRONMENT_READER_H

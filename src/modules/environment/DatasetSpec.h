#ifndef DCP_ENVIRONMENT_DATASET_SPEC_H
#define DCP_ENVIRONMENT_DATASET_SPEC_H

#include <cstddef>
#include <string>
#include <variant>

namespace dcp::environment {
/** @brief 环境数据的显式布局，不依赖消费者的枚举类型或编号。 */
enum class DatasetLayout
{
    kGebco,
    kDirectSoundSpeed,
    kWoaTemperature,
    kWoaSalinity
};
/** @brief 自有数据源选择；变量名为空时采用布局约定，timeIndex 为实际记录索引。 */
struct DatasetSelection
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
    DatasetSelection selection;
    std::string quantity;
    std::string valueVariable;
};
/** @brief 校验显式布局并解析其固定变量名；不访问文件。 */
std::variant<DatasetSpec, EnvironmentReadFailure> MakeDatasetSpec(DatasetSelection options);
}  // namespace dcp::environment

#endif  // DCP_ENVIRONMENT_DATASET_SPEC_H

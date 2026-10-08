#ifndef DCP_ENVIRONMENT_DATASET_SPEC_H
#define DCP_ENVIRONMENT_DATASET_SPEC_H

#include <cstddef>
#include <string>
#include <variant>

#include "environment/Contract/DatasetSelection.h"

namespace dcp::environment {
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
}  // namespace dcp::environment

#endif  // DCP_ENVIRONMENT_DATASET_SPEC_H

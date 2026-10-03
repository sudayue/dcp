#ifndef DCP_ENVIRONMENT_DATASET_SPEC_H
#define DCP_ENVIRONMENT_DATASET_SPEC_H

#include <string>
#include <variant>

#include "dcp/acoustic/EnvironmentOptions.h"

namespace dcp::environment {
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
    acoustic::DatasetOptions selection;
    std::string quantity;
    std::string valueVariable;
};
/** @brief 校验显式布局并解析其固定变量名；不访问文件。 */
std::variant<DatasetSpec, EnvironmentReadFailure> MakeDatasetSpec(acoustic::DatasetOptions options);
}  // namespace dcp::environment

#endif  // DCP_ENVIRONMENT_DATASET_SPEC_H

#ifndef DCP_ACOUSTIC_ENVIRONMENT_SELECTION_H
#define DCP_ACOUSTIC_ENVIRONMENT_SELECTION_H

#include <variant>

#include "dcp/acoustic/EnvironmentOptions.h"
#include "environment/DatasetSpec.h"

namespace dcp::acoustic {
/** @brief 显式转换公开数据选择并校验环境合同；返回自有选择或明确失败，不读取文件。 */
std::variant<environment::DatasetSpec, environment::EnvironmentReadFailure> MakeEnvironmentDatasetSpec(
    const DatasetOptions& options
);
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_ENVIRONMENT_SELECTION_H

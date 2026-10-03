#include "DatasetSpec.h"

#include <utility>

namespace dcp::environment {
std::variant<DatasetSpec, EnvironmentReadFailure> MakeDatasetSpec(acoustic::DatasetOptions options)
{
    if (options.path.empty() || options.path.size() > 4096 || options.path.find('\0') != std::string::npos ||
        options.datasetId.empty() || options.datasetId.size() > 256 ||
        options.datasetId.find('\0') != std::string::npos) {
        return EnvironmentReadFailure{EnvironmentReadCode::kInvalidInput, "数据路径或数据集标识无效"};
    }
    std::string quantity;
    std::string variable;
    switch (options.layout) {
        case acoustic::DatasetLayout::kGebco:
            quantity = "elevation.m";
            variable = "elevation";
            break;
        case acoustic::DatasetLayout::kDirectSoundSpeed:
            quantity = "sound_speed.m_per_s";
            variable = "sp_array";
            break;
        case acoustic::DatasetLayout::kWoaTemperature:
            quantity = "temperature.celsius";
            variable = "t_an";
            break;
        case acoustic::DatasetLayout::kWoaSalinity:
            quantity = "salinity.practical";
            variable = "s_an";
            break;
        default:
            return EnvironmentReadFailure{EnvironmentReadCode::kInvalidInput, "不支持的数据布局"};
    }
    if (!options.valueVariable.empty()) {
        variable = options.valueVariable;
    }
    for (const auto* name : {&variable, &options.longitudeVariable, &options.latitudeVariable, &options.depthVariable,
                             &options.timeVariable}) {
        if (name->empty() || name->size() > 256 || name->find('\0') != std::string::npos) {
            return EnvironmentReadFailure{EnvironmentReadCode::kInvalidInput, "数据变量名无效"};
        }
    }
    return DatasetSpec{std::move(options), std::move(quantity), std::move(variable)};
}
}  // namespace dcp::environment

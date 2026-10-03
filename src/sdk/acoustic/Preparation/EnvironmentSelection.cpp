#include "EnvironmentSelection.h"

#include <utility>

namespace dcp::acoustic {
std::variant<environment::DatasetSpec, environment::EnvironmentReadFailure> MakeEnvironmentDatasetSpec(
    const DatasetOptions& options
)
{
    environment::DatasetSelection selection;
    switch (options.layout) {
        case DatasetLayout::kGebco:
            selection.layout = environment::DatasetLayout::kGebco;
            break;
        case DatasetLayout::kDirectSoundSpeed:
            selection.layout = environment::DatasetLayout::kDirectSoundSpeed;
            break;
        case DatasetLayout::kWoaTemperature:
            selection.layout = environment::DatasetLayout::kWoaTemperature;
            break;
        case DatasetLayout::kWoaSalinity:
            selection.layout = environment::DatasetLayout::kWoaSalinity;
            break;
        default:
            return environment::EnvironmentReadFailure{
                environment::EnvironmentReadCode::kInvalidInput, "不支持的数据布局"
            };
    }
    selection.path = options.path;
    selection.datasetId = options.datasetId;
    selection.valueVariable = options.valueVariable;
    selection.longitudeVariable = options.longitudeVariable;
    selection.latitudeVariable = options.latitudeVariable;
    selection.depthVariable = options.depthVariable;
    selection.timeVariable = options.timeVariable;
    selection.timeIndex = options.timeIndex;
    return environment::MakeDatasetSpec(std::move(selection));
}
}  // namespace dcp::acoustic

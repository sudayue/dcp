#ifndef DCP_ENVIRONMENT_DATASET_SELECTION_H
#define DCP_ENVIRONMENT_DATASET_SELECTION_H

#include <cstddef>
#include <string>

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
}  // namespace dcp::environment

#endif  // DCP_ENVIRONMENT_DATASET_SELECTION_H

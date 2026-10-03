#ifndef DCP_ACOUSTIC_SECTION_TASK_H
#define DCP_ACOUSTIC_SECTION_TASK_H

#include <cstddef>
#include <string>

#include "EnvironmentSection.h"
#include "dcp/acoustic/SolverParameters.h"

namespace dcp::acoustic {
enum class SourceRole
{
    kSingle = 0,
    kTransmit = 1,
    kReceive = 2
};
/** @brief 断面任务；经 codec 或本地准备后，由 FastAcousticInput::Prepare 建立求解不变量。 */
struct SectionTask
{
    std::string calculationId;
    std::string taskId;
    std::size_t sectionIndex = 0;
    SourceRole sourceRole = SourceRole::kSingle;
    double bearingDeg = 0.0;
    double frequencyHz = 0.0;
    double sourceDepthM = 0.0;
    ReceiverGrid grid;
    SolverParameters solver;
    EnvironmentSection environment;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_SECTION_TASK_H

#ifndef DCP_ACOUSTIC_SECTION_INPUT_H
#define DCP_ACOUSTIC_SECTION_INPUT_H

#include "AcousticMedium.h"
#include "acoustic/Contract/SolverParameters.h"

namespace dcp::acoustic {
/** @brief 内存断面输入，持有请求参数与全部物理数组；不包含任务或来源信息。 */
struct SectionInput
{
    double frequencyHz = 0.0;
    double sourceDepthM = 0.0;
    ReceiverGrid grid;
    SolverParameters solver;
    AcousticMedium medium;
};
}  // namespace dcp::acoustic
#endif  // DCP_ACOUSTIC_SECTION_INPUT_H

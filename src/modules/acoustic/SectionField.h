#ifndef DCP_ACOUSTIC_SECTION_FIELD_H
#define DCP_ACOUSTIC_SECTION_FIELD_H

#include <vector>

#include "acoustic/Contract/SolverParameters.h"

namespace dcp::acoustic {
/** @brief 自有 TL 场；tlDb[depthIndex * rangeM.size() + rangeIndex]，结果独立于输入存活。 */
struct SectionField
{
    std::vector<double> rangeM;
    std::vector<double> depthM;
    std::vector<double> tlDb;
    double minTlDb = 0.0;
    double displayMinTlDb = 0.0;
    SolverParameters effectiveParameters;
};
}  // namespace dcp::acoustic
#endif  // DCP_ACOUSTIC_SECTION_FIELD_H

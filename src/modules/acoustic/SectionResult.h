#ifndef DCP_ACOUSTIC_SECTION_RESULT_H
#define DCP_ACOUSTIC_SECTION_RESULT_H

#include <vector>

#include "SectionTask.h"

namespace dcp::acoustic {
/** @brief 自有单断面结果；tlDb[depthIndex * rangeM.size() + rangeIndex]。 */
struct SectionResult
{
    std::string calculationId;
    std::string taskId;
    std::size_t sectionIndex = 0;
    SourceRole sourceRole = SourceRole::kSingle;
    double bearingDeg = 0.0;
    double frequencyHz = 0.0;
    double sourceDepthM = 0.0;
    std::vector<double> rangeM;
    std::vector<double> depthM;
    std::vector<double> tlDb;
    double minTlDb = 0.0;
    double displayMinTlDb = 0.0;
    SolverParameters effectiveParameters;
    std::vector<environment::DataSourceRecord> provenance;
    std::string preparationRule;
    std::vector<std::string> warnings;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_SECTION_RESULT_H

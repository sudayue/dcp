#ifndef DCP_ACOUSTIC_SECTION_MESSAGES_H
#define DCP_ACOUSTIC_SECTION_MESSAGES_H

#include <cstddef>
#include <string>
#include <vector>

#include "acoustic/CalculationPlan.h"
#include "acoustic/FieldComposition.h"
#include "acoustic/SectionInput.h"

namespace dcp::acoustic {
/** @brief 业务关联；物理声源参数仅由任务输入或结果消息各自持有。 */
struct SectionIdentity
{
    std::string calculationId;
    std::string taskId;
    std::size_t sectionIndex = 0;
    SourceRole sourceRole = SourceRole::kSingle;
    double bearingDeg = 0.0;
};
struct SectionTaskMessage
{
    SectionIdentity identity;
    PreparationRecord preparation;
    SectionInput input;
};
struct SectionResultMessage
{
    SectionIdentity identity;
    SectionOutput output;
};
}  // namespace dcp::acoustic
#endif  // DCP_ACOUSTIC_SECTION_MESSAGES_H

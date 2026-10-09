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

    /** @brief 比较完整业务关联；方位按原始数值精确比较，不归一化或使用容差。 */
    bool operator==(const SectionIdentity& other) const
    {
        return calculationId == other.calculationId && taskId == other.taskId && sectionIndex == other.sectionIndex &&
               sourceRole == other.sourceRole && bearingDeg == other.bearingDeg;
    }
    bool operator!=(const SectionIdentity& other) const { return !(*this == other); }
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

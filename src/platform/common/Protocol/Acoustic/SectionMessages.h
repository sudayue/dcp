#ifndef DCP_ACOUSTIC_SECTION_MESSAGES_H
#define DCP_ACOUSTIC_SECTION_MESSAGES_H

#include <cstddef>
#include <string>
#include <vector>

#include "acoustic/SectionField.h"
#include "acoustic/SectionInput.h"

namespace dcp::acoustic {
enum class SourceRole
{
    kSingle = 0,
    kTransmit = 1,
    kReceive = 2
};
/** @brief 业务关联；物理声源参数仅由任务输入或结果消息各自持有。 */
struct SectionIdentity
{
    std::string calculationId;
    std::string taskId;
    std::size_t sectionIndex = 0;
    SourceRole sourceRole = SourceRole::kSingle;
    double bearingDeg = 0.0;
};
/** @brief SDK 准备过程的回执信息，随业务消息传递，不进入求解器。 */
struct PreparationRecord
{
    std::vector<DataSourceRecord> provenance;
    std::string preparationRule = "global.fast.v1";
    std::vector<std::string> warnings;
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
    PreparationRecord preparation;
    double frequencyHz = 0.0;
    double sourceDepthM = 0.0;
    SectionField field;
};
}  // namespace dcp::acoustic
#endif  // DCP_ACOUSTIC_SECTION_MESSAGES_H

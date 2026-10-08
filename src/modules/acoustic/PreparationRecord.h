#ifndef DCP_ACOUSTIC_PREPARATION_RECORD_H
#define DCP_ACOUSTIC_PREPARATION_RECORD_H

#include <string>
#include <vector>

#include "acoustic/Contract/Provenance.h"

namespace dcp::acoustic {
/** @brief 声学准备的实际来源、规则和告警；不含传输与求解身份。 */
struct PreparationRecord
{
    std::vector<DataSourceRecord> provenance;
    std::string preparationRule = "global.fast.v1";
    std::vector<std::string> warnings;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_PREPARATION_RECORD_H

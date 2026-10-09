#ifndef DCP_ACOUSTIC_PROVENANCE_H
#define DCP_ACOUSTIC_PROVENANCE_H

#include <cstddef>
#include <string>

namespace dcp::acoustic {
/** @brief 实际数据来源；fingerprint 是读取时的稳定文件标识，观测标志表示实际处理。 */
struct DataSourceRecord
{
    std::string datasetId;
    std::string quantity;
    std::string fingerprint;
    std::size_t timeIndex = 0;
    bool observationsApplied = false;

    /** @brief 比较完整的实际来源身份及处理记录。 */
    bool operator==(const DataSourceRecord& other) const
    {
        return datasetId == other.datasetId && quantity == other.quantity && fingerprint == other.fingerprint &&
               timeIndex == other.timeIndex && observationsApplied == other.observationsApplied;
    }
    bool operator!=(const DataSourceRecord& other) const { return !(*this == other); }
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_PROVENANCE_H

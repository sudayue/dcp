/** @brief 发布者显式转交的一次消费权；对象引用本身不授予撤销权。 */
#ifndef DCP_CONTRACTS_DATA_CONSUMPTION_H
#define DCP_CONTRACTS_DATA_CONSUMPTION_H

#include <string>
#include <utility>

#include "DataReference.h"

namespace dcp::data {
/** @brief 凭证只随明确的业务转交移动；不得写入日志、HTTP 或引用摘要。 */
struct DataConsumption
{
    DataReference reference;
    std::string token;

    DataConsumption(DataReference reference, std::string token)
        : reference(std::move(reference))
        , token(std::move(token))
    {
    }
    DataConsumption(DataConsumption&&) noexcept = default;
    DataConsumption& operator=(DataConsumption&&) noexcept = default;
    DataConsumption(const DataConsumption&) = delete;
    DataConsumption& operator=(const DataConsumption&) = delete;
};
}  // namespace dcp::data

#endif  // DCP_CONTRACTS_DATA_CONSUMPTION_H

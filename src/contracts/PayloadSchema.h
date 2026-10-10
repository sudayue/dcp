/** @brief 不依赖插件描述的输入/输出数据合同。 */
#ifndef DCP_CONTRACTS_PAYLOAD_SCHEMA_H
#define DCP_CONTRACTS_PAYLOAD_SCHEMA_H

#include <cstdint>
#include <string>

#include "PayloadEncoding.h"

namespace dcp {
/** @brief 一个操作的输入或输出数据合同；候选结果允许 id 暂缺。 */
struct PayloadSchema
{
    std::string id;
    std::uint32_t version = 1;
    execution_contract::PayloadEncoding encoding = execution_contract::PayloadEncoding::kJson;
};
bool operator==(const PayloadSchema& left, const PayloadSchema& right) noexcept;
bool operator!=(const PayloadSchema& left, const PayloadSchema& right) noexcept;
}  // namespace dcp
#endif

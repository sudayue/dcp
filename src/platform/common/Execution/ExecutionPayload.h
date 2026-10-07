/** @file ExecutionPayload.h
 * @brief 平台只传递 schema 与有长度的业务字节，不解释算法数据。
 */
#ifndef DCP_COMMON_EXECUTION_EXECUTION_PAYLOAD_H
#define DCP_COMMON_EXECUTION_EXECUTION_PAYLOAD_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <variant>

#include "PayloadEncoding.h"
#include "common/Data/core/DataReference.h"

namespace dcp::execution_contract {

/** @brief inline拥有字节与DataRef互斥；引用始终按真实长度计费。
 * 业务执行器只接收已经校验/拥有的inline数据，数据RPC负责获取与摘要验证。
 */
struct ExecutionPayload
{
    std::string schemaId;
    std::uint32_t schemaVersion = 1;
    PayloadEncoding encoding = PayloadEncoding::kJson;
    std::variant<std::string, data::DataReference> body;
    std::size_t ByteSize() const noexcept
    {
        if (const auto* bytes = std::get_if<std::string>(&body)) {
            return bytes->size();
        }
        return static_cast<std::size_t>(std::get<data::DataReference>(body).length);
    }
    bool IsInline() const noexcept { return std::holds_alternative<std::string>(body); }
    const data::DataReference* Reference() const noexcept { return std::get_if<data::DataReference>(&body); }
    const std::string& InlineData() const { return std::get<std::string>(body); }
    std::string& InlineData() { return std::get<std::string>(body); }
    std::string TakeInlineData() &&
    {
        auto bytes = std::move(std::get<std::string>(body));
        body = std::string{};
        return bytes;
    }
};

}  // namespace dcp::execution_contract

#endif  // DCP_COMMON_EXECUTION_EXECUTION_PAYLOAD_H

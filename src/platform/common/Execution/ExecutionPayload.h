/** @file ExecutionPayload.h
 * @brief 平台只传递 schema 与有长度的业务字节，不解释算法数据。
 */
#ifndef DCP_COMMON_EXECUTION_EXECUTION_PAYLOAD_H
#define DCP_COMMON_EXECUTION_EXECUTION_PAYLOAD_H

#include <cstdint>
#include <string>

namespace dcp::execution_contract {

/** @brief 明确的业务编码；无隐式字符串或 Base64 转换。 */
enum class PayloadEncoding
{
    kJson,
    kProtobuf,
};

/** @brief 拥有业务字节与独立 schema 信息；data 可包含 NUL 和非 UTF-8。 */
struct ExecutionPayload
{
    std::string schemaId;
    std::uint32_t schemaVersion = 1;
    PayloadEncoding encoding = PayloadEncoding::kJson;
    std::string data;
};

}  // namespace dcp::execution_contract

#endif  // DCP_COMMON_EXECUTION_EXECUTION_PAYLOAD_H

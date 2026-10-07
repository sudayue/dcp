#ifndef DCP_COMMON_EXECUTION_PAYLOAD_ENCODING_H
#define DCP_COMMON_EXECUTION_PAYLOAD_ENCODING_H

namespace dcp::execution_contract {
/** @brief 业务字节编码；引用描述与inline载荷使用同一编码合同。 */
enum class PayloadEncoding
{
    kJson,
    kProtobuf,
};
}  // namespace dcp::execution_contract
#endif

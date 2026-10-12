/** @brief 业务编码和拥有字节；不管理存储或运行生命周期。 */
#ifndef DCP_CONTRACTS_PAYLOAD_CONTRACT_H
#define DCP_CONTRACTS_PAYLOAD_CONTRACT_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace dcp::execution_contract {
/** @brief 明确的业务字节编码；未指定状态不得推断为 JSON。 */
enum class PayloadEncoding
{
    kUnspecified,
    kJson,
    kProtobuf,
};
}  // namespace dcp::execution_contract
namespace dcp {
using execution_contract::PayloadEncoding;
/** @brief 校验边界编码，未指定或未知枚举返回诊断。 */
std::optional<std::string> ValidatePayloadEncoding(PayloadEncoding encoding);
}  // namespace dcp
namespace dcp::execution_contract {
/** @brief 算法业务值拥有完整字节；本地文件与传输由运行时交付层管理。 */
class ExecutionPayload final
{
public:
    ExecutionPayload() = default;
    ExecutionPayload(ExecutionPayload&&) noexcept = default;
    ExecutionPayload& operator=(ExecutionPayload&&) noexcept = default;
    ExecutionPayload(const ExecutionPayload&) = delete;
    ExecutionPayload& operator=(const ExecutionPayload&) = delete;
    ExecutionPayload(PayloadEncoding encoding, std::string bytes)
        : m_encoding(encoding)
        , m_bytes(std::move(bytes))
    {
    }
    PayloadEncoding Encoding() const noexcept { return m_encoding; }
    std::size_t ByteSize() const noexcept { return m_bytes.size(); }
    /** @brief 借用字节至值移动或销毁；调用方不能跨越该使用期保存引用。 */
    const std::string& Bytes() const noexcept { return m_bytes; }
    std::string& Bytes() noexcept { return m_bytes; }
    /** @brief 转移字节，原值保留编码及空字节，不重编码或复制数据。 */
    std::string TakeBytes() && { return std::exchange(m_bytes, std::string{}); }

private:
    PayloadEncoding m_encoding = PayloadEncoding::kUnspecified;
    std::string m_bytes;
};
}  // namespace dcp::execution_contract

#endif  // DCP_CONTRACTS_PAYLOAD_CONTRACT_H

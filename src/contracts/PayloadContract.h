/** @brief 共享数据格式、拥有载荷、引用及一次消费权；不管理存储或运行生命周期。 */
#ifndef DCP_CONTRACTS_PAYLOAD_CONTRACT_H
#define DCP_CONTRACTS_PAYLOAD_CONTRACT_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace dcp::execution_contract {
/** @brief 业务字节编码；引用描述与inline载荷使用同一编码合同。 */
enum class PayloadEncoding
{
    kJson,
    kProtobuf,
};
}  // namespace dcp::execution_contract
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
/** @brief 校验完整数据合同；候选结果暂缺 schema 时由执行器提交边界补齐后再校验。 */
std::optional<std::string> ValidatePayloadSchema(const PayloadSchema& schema);
}  // namespace dcp
namespace dcp::execution_contract {
/** @brief 算法候选结果的合同和拥有字节，不管理运行生命周期。 */
struct InlinePayload
{
    PayloadSchema schema;
    std::string bytes;
};

/** @brief 算法业务值拥有完整字节；本地文件与传输由运行时交付层管理。 */
class ExecutionPayload final
{
public:
    ExecutionPayload() = default;
    ExecutionPayload(ExecutionPayload&&) noexcept = default;
    ExecutionPayload& operator=(ExecutionPayload&&) noexcept = default;
    ExecutionPayload(const ExecutionPayload&) = delete;
    ExecutionPayload& operator=(const ExecutionPayload&) = delete;
    ExecutionPayload(PayloadSchema schema, std::string bytes)
        : m_body{std::move(schema), std::move(bytes)}
    {
    }
    ExecutionPayload(std::string schemaId, std::uint32_t schemaVersion, PayloadEncoding encoding, std::string bytes)
        : ExecutionPayload(PayloadSchema{std::move(schemaId), schemaVersion, encoding}, std::move(bytes))
    {
    }
    const PayloadSchema& Schema() const noexcept { return m_body.schema; }
    std::size_t ByteSize() const noexcept { return m_body.bytes.size(); }
    /** @brief 借用字节至值移动或销毁；调用方不能跨越该使用期保存引用。 */
    const std::string& Bytes() const noexcept { return m_body.bytes; }
    std::string& Bytes() noexcept { return m_body.bytes; }
    void SetSchema(PayloadSchema schema) { m_body.schema = std::move(schema); }
    /** @brief 转移字节，原值保留合同及空字节，不重编码或复制数据。 */
    std::string TakeBytes() && { return std::exchange(m_body.bytes, std::string{}); }

private:
    InlinePayload m_body;
};
}  // namespace dcp::execution_contract

#endif  // DCP_CONTRACTS_PAYLOAD_CONTRACT_H

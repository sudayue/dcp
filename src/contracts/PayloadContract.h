/** @brief 共享数据格式、拥有载荷、引用及一次消费权；不管理存储或运行生命周期。 */
#ifndef DCP_CONTRACTS_PAYLOAD_CONTRACT_H
#define DCP_CONTRACTS_PAYLOAD_CONTRACT_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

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
namespace dcp::data {
inline constexpr std::size_t kInlineBytes = 64 * 1024;

struct DataReference
{
    std::string nodeInstanceId;
    std::string producerInstanceId;
    std::string objectId;
    PayloadSchema schema;
    std::uint64_t length = 0;
    std::string sha256;
};
bool operator==(const DataReference& left, const DataReference& right) noexcept;
bool operator!=(const DataReference& left, const DataReference& right) noexcept;
/** @brief 校验纯值身份与长度；无时钟、I/O或后台行为。 */
std::optional<std::string> ValidateReference(const DataReference& reference);
}  // namespace dcp::data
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
namespace dcp::execution_contract {

/** @brief 拥有业务字节及其唯一 schema；候选结果允许 schema 暂缺。 */
struct InlinePayload
{
    PayloadSchema schema;
    std::string bytes;
};

/** @brief inline/DataRef 互斥，各分支只维护一份 schema；引用按真实长度计费。
 * 字段有效性由信任边界校验。业务执行器只接收已经校验/拥有的 inline 数据。
 */
class ExecutionPayload final
{
public:
    ExecutionPayload() = default;
    ExecutionPayload(ExecutionPayload&&) noexcept = default;
    ExecutionPayload& operator=(ExecutionPayload&&) noexcept = default;
    ExecutionPayload(const ExecutionPayload&) = delete;
    ExecutionPayload& operator=(const ExecutionPayload&) = delete;
    ExecutionPayload(PayloadSchema schema, std::string bytes)
        : m_body(InlinePayload{std::move(schema), std::move(bytes)})
    {
    }
    ExecutionPayload(std::string schemaId, std::uint32_t schemaVersion, PayloadEncoding encoding, std::string bytes)
        : ExecutionPayload(PayloadSchema{std::move(schemaId), schemaVersion, encoding}, std::move(bytes))
    {
    }
    /** @brief 拥有引用；其 schema 直接来自 reference，不另存可分离副本。 */
    explicit ExecutionPayload(data::DataReference reference)
        : m_body(ReferencedPayload{std::move(reference), std::nullopt})
    {
    }
    /** @brief 接收已校验的引用与消费权，schema 仍只来自引用。 */
    explicit ExecutionPayload(data::DataConsumption consumption)
        : m_body(ReferencedPayload{std::move(consumption.reference), std::move(consumption.token)})
    {
    }
    /** @brief 借用当前分支的唯一 schema；替换分支或销毁载荷后借用失效。 */
    const PayloadSchema& Schema() const noexcept
    {
        if (const auto* payload = std::get_if<InlinePayload>(&m_body)) {
            return payload->schema;
        }
        return std::get<ReferencedPayload>(m_body).reference.schema;
    }
    std::size_t ByteSize() const noexcept
    {
        if (const auto* payload = std::get_if<InlinePayload>(&m_body)) {
            return payload->bytes.size();
        }
        return static_cast<std::size_t>(std::get<ReferencedPayload>(m_body).reference.length);
    }
    bool IsInline() const noexcept { return std::holds_alternative<InlinePayload>(m_body); }
    const data::DataReference* Reference() const noexcept
    {
        if (const auto* payload = std::get_if<ReferencedPayload>(&m_body)) {
            return &payload->reference;
        }
        return nullptr;
    }
    /** @brief 显式复制只读引用，不复制业务字节或消费权；inline 分支误用抛出 std::invalid_argument。 */
    ExecutionPayload MakeReadOnlyReference() const
    {
        if (const auto* reference = Reference()) {
            return ExecutionPayload(*reference);
        }
        throw std::invalid_argument("inline 字节不能作为只读引用复制");
    }
    /** @brief 仅借用本次明确委托的消费凭证；无消费权时返回 nullptr，禁止记录或对外展示。 */
    const std::string* ConsumptionToken() const noexcept
    {
        const auto* payload = std::get_if<ReferencedPayload>(&m_body);
        if (!payload || !payload->consumptionToken) {
            return nullptr;
        }
        return &*payload->consumptionToken;
    }
    /** @brief 取走消费权并留下相同的只读引用，供业务成功后显式确认。 */
    std::optional<data::DataConsumption> TakeConsumption()
    {
        auto* payload = std::get_if<ReferencedPayload>(&m_body);
        if (!payload || !payload->consumptionToken) {
            return std::nullopt;
        }
        auto reference = payload->reference;
        data::DataConsumption result(std::move(reference), std::move(*payload->consumptionToken));
        payload->consumptionToken.reset();
        return result;
    }
    const InlinePayload* Inline() const noexcept { return std::get_if<InlinePayload>(&m_body); }
    const std::string& InlineData() const { return std::get<InlinePayload>(m_body).bytes; }
    std::string& InlineData() { return std::get<InlinePayload>(m_body).bytes; }
    /** @brief 建立 inline 合同；引用分支不可修改，误用抛出 std::bad_variant_access。 */
    void SetInlineSchema(PayloadSchema schema) { std::get<InlinePayload>(m_body).schema = std::move(schema); }
    /** @brief inline 转为同合同引用；schema/长度不匹配抛出 std::invalid_argument，原值保持。
     * 引用分支误用抛出 std::bad_variant_access；引用字段有效性仍由信任边界校验。
     */
    void Externalize(data::DataReference reference)
    {
        CheckExternalReference(reference);
        m_body = ReferencedPayload{std::move(reference), std::nullopt};
    }
    /** @brief 发布同合同数据并显式转交消费权；唯一凭证不能通过复制载荷分发。 */
    void Externalize(data::DataConsumption consumption)
    {
        CheckExternalReference(consumption.reference);
        m_body = ReferencedPayload{std::move(consumption.reference), std::move(consumption.token)};
    }
    /** @brief 已校验字节替换引用并继承其 schema；长度不符抛出 std::invalid_argument，原值保持。 */
    void Materialize(std::string bytes)
    {
        if (ConsumptionToken()) {
            throw std::invalid_argument("拥有字节前必须取走消费凭证并由业务流程确认");
        }
        const auto& reference = std::get<ReferencedPayload>(m_body).reference;
        if (bytes.size() != reference.length) {
            throw std::invalid_argument("拥有字节与数据引用长度不一致");
        }
        InlinePayload payload{reference.schema, std::move(bytes)};
        m_body = std::move(payload);
    }
    /** @brief 取走 inline 字节，保留 schema 和空 inline 分支；误用抛出 std::bad_variant_access。 */
    std::string TakeInlineData() &&
    {
        auto bytes = std::move(std::get<InlinePayload>(m_body).bytes);
        std::get<InlinePayload>(m_body).bytes.clear();
        return bytes;
    }

private:
    /** @brief 引用始终只存一份；可选凭证由不可复制的 ExecutionPayload 独占。 */
    struct ReferencedPayload
    {
        data::DataReference reference;
        std::optional<std::string> consumptionToken;
    };

    void CheckExternalReference(const data::DataReference& reference) const
    {
        const auto& payload = std::get<InlinePayload>(m_body);
        if (reference.schema != payload.schema || reference.length != payload.bytes.size()) {
            throw std::invalid_argument("发布引用与载荷 schema 或长度不一致");
        }
    }

    std::variant<InlinePayload, ReferencedPayload> m_body;
};

}  // namespace dcp::execution_contract

#endif  // DCP_CONTRACTS_PAYLOAD_CONTRACT_H

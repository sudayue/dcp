/** @file ExecutionPayload.h
 * @brief 平台只传递 schema 与有长度的业务字节，不解释算法数据。
 */
#ifndef DCP_CONTRACTS_EXECUTION_PAYLOAD_H
#define DCP_CONTRACTS_EXECUTION_PAYLOAD_H

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "DataReference.h"
#include "PayloadSchema.h"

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
        : m_body(std::move(reference))
    {
    }
    const std::string& SchemaId() const noexcept
    {
        if (const auto* payload = std::get_if<InlinePayload>(&m_body)) {
            return payload->schema.id;
        }
        return std::get<data::DataReference>(m_body).schemaId;
    }
    std::uint32_t SchemaVersion() const noexcept
    {
        if (const auto* payload = std::get_if<InlinePayload>(&m_body)) {
            return payload->schema.version;
        }
        return std::get<data::DataReference>(m_body).schemaVersion;
    }
    PayloadEncoding Encoding() const noexcept
    {
        if (const auto* payload = std::get_if<InlinePayload>(&m_body)) {
            return payload->schema.encoding;
        }
        return std::get<data::DataReference>(m_body).encoding;
    }
    PayloadSchema Schema() const { return {SchemaId(), SchemaVersion(), Encoding()}; }
    std::size_t ByteSize() const noexcept
    {
        if (const auto* payload = std::get_if<InlinePayload>(&m_body)) {
            return payload->bytes.size();
        }
        return static_cast<std::size_t>(std::get<data::DataReference>(m_body).length);
    }
    bool IsInline() const noexcept { return std::holds_alternative<InlinePayload>(m_body); }
    const data::DataReference* Reference() const noexcept { return std::get_if<data::DataReference>(&m_body); }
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
        const auto& payload = std::get<InlinePayload>(m_body);
        if (reference.schemaId != payload.schema.id || reference.schemaVersion != payload.schema.version ||
            reference.encoding != payload.schema.encoding || reference.length != payload.bytes.size()) {
            throw std::invalid_argument("发布引用与载荷 schema 或长度不一致");
        }
        m_body = std::move(reference);
    }
    /** @brief 已校验字节替换引用并继承其 schema；长度不符抛出 std::invalid_argument，原值保持。 */
    void Materialize(std::string bytes)
    {
        const auto& reference = std::get<data::DataReference>(m_body);
        if (bytes.size() != reference.length) {
            throw std::invalid_argument("拥有字节与数据引用长度不一致");
        }
        InlinePayload payload{{reference.schemaId, reference.schemaVersion, reference.encoding}, std::move(bytes)};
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
    std::variant<InlinePayload, data::DataReference> m_body;
};

}  // namespace dcp::execution_contract

#endif  // DCP_CONTRACTS_EXECUTION_PAYLOAD_H

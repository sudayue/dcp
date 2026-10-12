#include "Payload.h"

#include <algorithm>
#include <exception>
#include <utility>

#include "Sha256.h"
#include "infra/identity/Uuid.h"

namespace dcp::payload {
Payload::Payload(PayloadSchema schema, std::string bytes)
    : m_schema(std::move(schema))
    , m_body(std::move(bytes))
{
}
Payload::Payload(PayloadSchema schema, FileLease file)
    : m_schema(std::move(schema))
    , m_body(std::move(file))
{
}
const PayloadSchema& Payload::Schema() const noexcept
{
    return m_schema;
}
std::size_t Payload::ByteSize() const noexcept
{
    if (const auto* bytes = std::get_if<std::string>(&m_body)) {
        return bytes->size();
    }
    return std::get<FileLease>(m_body).Size();
}
bool Payload::IsMemory() const noexcept
{
    return std::holds_alternative<std::string>(m_body);
}
std::string Payload::Digest() const
{
    if (const auto* bytes = std::get_if<std::string>(&m_body)) {
        return Sha256::Calculate(*bytes);
    }
    return std::get<FileLease>(m_body).Sha256();
}
bool Payload::IsStoredBy(const FileStore& store, const std::string& objectId) const
{
    const auto* file = std::get_if<FileLease>(&m_body);
    return file && store.Owns(objectId, *file);
}
bool Payload::Read(std::size_t offset, char* buffer, std::size_t length, std::size_t& bytesRead, std::string& error)
    const
{
    bytesRead = 0;
    if (offset > ByteSize() || (length != 0 && !buffer)) {
        error = "载荷读取参数无效";
        return false;
    }
    if (const auto* bytes = std::get_if<std::string>(&m_body)) {
        bytesRead = std::min(length, bytes->size() - offset);
        if (bytesRead != 0) {
            std::copy_n(bytes->data() + offset, bytesRead, buffer);
        }
        return true;
    }
    return std::get<FileLease>(m_body).Read(offset, buffer, length, bytesRead, error);
}
std::variant<std::string, FileFailure> Payload::TakeBytes(std::size_t maxBytes) &&
{
    if (ByteSize() > maxBytes) {
        return FileFailure{FileCode::kCapacity, "载荷超过已预留的内存预算"};
    }
    if (auto* bytes = std::get_if<std::string>(&m_body)) {
        return std::exchange(*bytes, {});
    }
    std::string bytes(ByteSize(), '\0');
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto length = std::min(kChunkBytes, bytes.size() - offset);
        std::size_t count = 0;
        std::string error;
        if (!Read(offset, bytes.data() + offset, length, count, error) || count != length) {
            return FileFailure{FileCode::kStorageError, std::move(error)};
        }
        offset += count;
    }
    return bytes;
}

struct PayloadReceiver::Impl
{
    PayloadSchema schema;
    std::size_t length = 0;
    std::size_t received = 0;
    std::string expectedSha256;
    enum class FileRetention
    {
        kTemporary,
        kRetained
    };
    FileRetention retention = FileRetention::kTemporary;
    // string/FileWriter 表示接收中；FileFailure 表示失败；monostate 表示已转交。
    std::variant<std::string, FileWriter, FileFailure, std::monostate> body;

    FileFailure Fail(FileFailure failure)
    {
        body = failure;
        return failure;
    }
};
PayloadReceiver::PayloadReceiver(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}
PayloadReceiver::PayloadReceiver(PayloadReceiver&&) noexcept = default;
PayloadReceiver& PayloadReceiver::operator=(PayloadReceiver&&) noexcept = default;
PayloadReceiver::~PayloadReceiver() = default;

std::variant<PayloadReceiver, FileFailure> PayloadReceiver::Begin(
    PayloadSchema schema, std::size_t length, std::size_t maxBytes, FileStore& store, std::string_view expectedSha256
)
{
    if (length > maxBytes) {
        return FileFailure{FileCode::kCapacity, "接收载荷超过任务字节上限"};
    }
    auto state = std::make_unique<Impl>();
    state->schema = std::move(schema);
    state->length = length;
    state->expectedSha256 = expectedSha256;
    if (length <= kInlineBytes) {
        std::get<std::string>(state->body).reserve(length);
        return PayloadReceiver(std::move(state));
    }
    const auto objectId = GenerateUuidV4();
    if (auto failure = store.Reserve(objectId, length)) {
        return *failure;
    }
    try {
        auto started = store.BeginWrite(objectId, length, expectedSha256);
        if (const auto* failure = std::get_if<FileFailure>(&started)) {
            store.Release(objectId);
            return *failure;
        }
        state->body = std::get<FileWriter>(std::move(started));
        return PayloadReceiver(std::move(state));
    } catch (...) {
        store.Release(objectId);
        throw;
    }
}

std::optional<FileFailure> PayloadReceiver::Write(std::string_view bytes)
{
    if (!m_impl || std::holds_alternative<std::monostate>(m_impl->body)) {
        return FileFailure{FileCode::kNotReady, "载荷接收已经结束"};
    }
    auto& state = *m_impl;
    if (const auto* failure = std::get_if<FileFailure>(&state.body)) {
        return *failure;
    }
    if (bytes.size() > kChunkBytes || bytes.size() > state.length - state.received) {
        return state.Fail({FileCode::kInvalidArgument, "接收块或累计长度超过声明上限"});
    }
    try {
        if (auto* memory = std::get_if<std::string>(&state.body)) {
            if (!bytes.empty()) {
                memory->append(bytes.data(), bytes.size());
            }
        } else if (auto failure = std::get<FileWriter>(state.body).Write(bytes)) {
            return state.Fail(std::move(*failure));
        }
        state.received += bytes.size();
        return std::nullopt;
    } catch (const std::exception& error) {
        return state.Fail({FileCode::kStorageError, "接收载荷异常：" + std::string(error.what())});
    }
}

std::variant<PayloadReceiver, FileFailure> PayloadReceiver::BeginReserved(
    PayloadSchema schema, std::size_t length, FileStore& store, const std::string& objectId,
    std::string_view expectedSha256
)
{
    auto state = std::make_unique<Impl>();
    state->schema = std::move(schema);
    state->length = length;
    state->expectedSha256 = expectedSha256;
    state->retention = Impl::FileRetention::kRetained;
    auto begun = store.BeginWrite(objectId, length, expectedSha256);
    if (const auto* failure = std::get_if<FileFailure>(&begun)) {
        return *failure;
    }
    state->body = std::get<FileWriter>(std::move(begun));
    return PayloadReceiver(std::move(state));
}

std::variant<Payload, FileFailure> PayloadReceiver::Finish()
{
    if (!m_impl || std::holds_alternative<std::monostate>(m_impl->body)) {
        return FileFailure{FileCode::kNotReady, "载荷接收已经结束"};
    }
    auto& state = *m_impl;
    if (const auto* failure = std::get_if<FileFailure>(&state.body)) {
        return *failure;
    }
    if (state.received != state.length) {
        return state.Fail({FileCode::kInvalidArgument, "载荷尚未完整接收"});
    }
    try {
        if (auto* memory = std::get_if<std::string>(&state.body)) {
            if (!state.expectedSha256.empty() && Sha256::Calculate(*memory) != state.expectedSha256) {
                return state.Fail({FileCode::kInvalidArgument, "内存载荷 SHA-256 不一致"});
            }
            Payload payload(std::move(state.schema), std::move(*memory));
            state.body = std::monostate{};
            return payload;
        }
        auto& writer = std::get<FileWriter>(state.body);
        auto committed = writer.Commit();
        if (const auto* failure = std::get_if<FileFailure>(&committed)) {
            return state.Fail(*failure);
        }
        auto taken = state.retention == Impl::FileRetention::kRetained ? writer.ReadFile() : writer.TakeFile();
        if (const auto* failure = std::get_if<FileFailure>(&taken)) {
            return state.Fail(*failure);
        }
        Payload payload(std::move(state.schema), std::get<FileLease>(std::move(taken)));
        state.body = std::monostate{};
        return payload;
    } catch (const std::exception& error) {
        return state.Fail({FileCode::kStorageError, "完成载荷接收异常：" + std::string(error.what())});
    }
}
}  // namespace dcp::payload

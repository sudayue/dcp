#include "Payload.h"

#include <algorithm>
#include <exception>
#include <utility>

#include "infra/crypto/Sha256.h"
#include "infra/identity/Uuid.h"

namespace dcp::payload {
Payload::Payload(std::string bytes)
    : m_body(std::move(bytes))
{
}
Payload::Payload(storage::FileLease file)
    : m_body(std::move(file))
{
}
std::size_t Payload::ByteSize() const noexcept
{
    if (const auto* bytes = std::get_if<std::string>(&m_body)) {
        return bytes->size();
    }
    return std::get<storage::FileLease>(m_body).Size();
}
bool Payload::IsMemory() const noexcept
{
    return std::holds_alternative<std::string>(m_body);
}
std::string Payload::Digest() const
{
    if (const auto* bytes = std::get_if<std::string>(&m_body)) {
        return crypto::Sha256::Calculate(*bytes);
    }
    return std::get<storage::FileLease>(m_body).Sha256();
}
bool Payload::IsStoredBy(const storage::FileStore& store, const std::string& objectId) const
{
    const auto* file = std::get_if<storage::FileLease>(&m_body);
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
    return std::get<storage::FileLease>(m_body).Read(offset, buffer, length, bytesRead, error);
}
std::variant<std::string, storage::FileFailure> Payload::TakeBytes(std::size_t maxBytes) &&
{
    if (ByteSize() > maxBytes) {
        return storage::FileFailure{storage::FileCode::kCapacity, "载荷超过已预留的内存预算"};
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
            return storage::FileFailure{storage::FileCode::kStorageError, std::move(error)};
        }
        offset += count;
    }
    return bytes;
}

PayloadReceiver::PayloadReceiver(std::size_t length, std::string_view expectedSha256, FileRetention retention)
    : m_length(length)
    , m_expectedSha256(expectedSha256)
    , m_retention(retention)
{
}
PayloadReceiver::PayloadReceiver(PayloadReceiver&& other) noexcept
    : m_length(other.m_length)
    , m_received(other.m_received)
    , m_expectedSha256(std::move(other.m_expectedSha256))
    , m_retention(other.m_retention)
    , m_body(std::move(other.m_body))
{
    other.m_body = std::monostate{};
}
PayloadReceiver& PayloadReceiver::operator=(PayloadReceiver&& other) noexcept
{
    if (this != &other) {
        m_length = other.m_length;
        m_received = other.m_received;
        m_expectedSha256 = std::move(other.m_expectedSha256);
        m_retention = other.m_retention;
        m_body = std::move(other.m_body);
        other.m_body = std::monostate{};
    }
    return *this;
}
PayloadReceiver::~PayloadReceiver() = default;

storage::FileFailure PayloadReceiver::Fail(storage::FileFailure failure)
{
    m_body = failure;
    return failure;
}

std::variant<PayloadReceiver, storage::FileFailure> PayloadReceiver::Begin(
    std::size_t length, std::size_t maxBytes, storage::FileStore& store, std::string_view expectedSha256
)
{
    if (length > maxBytes) {
        return storage::FileFailure{storage::FileCode::kCapacity, "接收载荷超过任务字节上限"};
    }
    PayloadReceiver receiver(length, expectedSha256, FileRetention::kTemporary);
    if (length <= kInlineBytes) {
        std::get<std::string>(receiver.m_body).reserve(length);
        return receiver;
    }
    const auto objectId = GenerateUuidV4();
    if (auto failure = store.Reserve(objectId, length)) {
        return *failure;
    }
    try {
        auto started = store.BeginWrite(objectId, length, expectedSha256);
        if (const auto* failure = std::get_if<storage::FileFailure>(&started)) {
            store.Release(objectId);
            return *failure;
        }
        receiver.m_body = std::get<storage::FileWriter>(std::move(started));
        return receiver;
    } catch (...) {
        store.Release(objectId);
        throw;
    }
}

std::optional<storage::FileFailure> PayloadReceiver::Write(std::string_view bytes)
{
    if (std::holds_alternative<std::monostate>(m_body)) {
        return storage::FileFailure{storage::FileCode::kNotReady, "载荷接收已经结束"};
    }
    if (const auto* failure = std::get_if<storage::FileFailure>(&m_body)) {
        return *failure;
    }
    if (bytes.size() > kChunkBytes || bytes.size() > m_length - m_received) {
        return Fail({storage::FileCode::kInvalidArgument, "接收块或累计长度超过声明上限"});
    }
    try {
        if (auto* memory = std::get_if<std::string>(&m_body)) {
            if (!bytes.empty()) {
                memory->append(bytes.data(), bytes.size());
            }
        } else if (auto failure = std::get<storage::FileWriter>(m_body).Write(bytes)) {
            return Fail(std::move(*failure));
        }
        m_received += bytes.size();
        return std::nullopt;
    } catch (const std::exception& error) {
        return Fail({storage::FileCode::kStorageError, "接收载荷异常：" + std::string(error.what())});
    }
}

std::variant<PayloadReceiver, storage::FileFailure> PayloadReceiver::BeginReserved(
    std::size_t length, storage::FileStore& store, const std::string& objectId, std::string_view expectedSha256
)
{
    PayloadReceiver receiver(length, expectedSha256, FileRetention::kRetained);
    auto begun = store.BeginWrite(objectId, length, expectedSha256);
    if (const auto* failure = std::get_if<storage::FileFailure>(&begun)) {
        return *failure;
    }
    receiver.m_body = std::get<storage::FileWriter>(std::move(begun));
    return receiver;
}

std::variant<Payload, storage::FileFailure> PayloadReceiver::Finish()
{
    if (std::holds_alternative<std::monostate>(m_body)) {
        return storage::FileFailure{storage::FileCode::kNotReady, "载荷接收已经结束"};
    }
    if (const auto* failure = std::get_if<storage::FileFailure>(&m_body)) {
        return *failure;
    }
    if (m_received != m_length) {
        return Fail({storage::FileCode::kInvalidArgument, "载荷尚未完整接收"});
    }
    try {
        if (auto* memory = std::get_if<std::string>(&m_body)) {
            if (!m_expectedSha256.empty() && crypto::Sha256::Calculate(*memory) != m_expectedSha256) {
                return Fail({storage::FileCode::kInvalidArgument, "内存载荷 SHA-256 不一致"});
            }
            Payload payload(std::move(*memory));
            m_body = std::monostate{};
            return payload;
        }
        auto& writer = std::get<storage::FileWriter>(m_body);
        auto committed = writer.Commit();
        if (const auto* failure = std::get_if<storage::FileFailure>(&committed)) {
            return Fail(*failure);
        }
        auto taken = m_retention == FileRetention::kRetained ? writer.ReadFile() : writer.TakeFile();
        if (const auto* failure = std::get_if<storage::FileFailure>(&taken)) {
            return Fail(*failure);
        }
        Payload payload(std::get<storage::FileLease>(std::move(taken)));
        m_body = std::monostate{};
        return payload;
    } catch (const std::exception& error) {
        return Fail({storage::FileCode::kStorageError, "完成载荷接收异常：" + std::string(error.what())});
    }
}
}  // namespace dcp::payload

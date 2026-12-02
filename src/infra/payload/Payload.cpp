#include "Payload.h"

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <utility>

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
Payload Payload::AdoptMemory(std::string_view bytes, MemoryOwner owner)
{
    if (!owner) {
        throw std::invalid_argument("外部载荷缺少所有权");
    }
    Payload result;
    result.m_body.emplace<AdoptedMemory>(bytes, std::move(owner));
    return result;
}
void* Payload::BorrowOwner(void (*release)(void*) noexcept) const noexcept
{
    const auto* adopted = std::get_if<AdoptedMemory>(&m_body);
    return adopted && adopted->owner.get_deleter() == release ? adopted->owner.get() : nullptr;
}
bool Payload::IsAdoptedMemory() const noexcept
{
    return std::holds_alternative<AdoptedMemory>(m_body);
}
Payload& Payload::operator=(Payload&& other) noexcept
{
    if (this != &other) {
        Release();
        m_body = std::move(other.m_body);
    }
    return *this;
}
std::size_t Payload::ByteSize() const noexcept
{
    if (const auto* bytes = std::get_if<std::string>(&m_body)) {
        return bytes->size();
    }
    if (const auto* adopted = std::get_if<AdoptedMemory>(&m_body)) {
        return adopted->owner ? adopted->bytes.size() : 0;
    }
    return std::get<storage::FileLease>(m_body).Size();
}
bool Payload::IsMemory() const noexcept
{
    return !std::holds_alternative<storage::FileLease>(m_body);
}
std::string_view Payload::MemoryBytes() const
{
    if (const auto* adopted = std::get_if<AdoptedMemory>(&m_body)) {
        return adopted->owner ? adopted->bytes : std::string_view{};
    }
    return std::get<std::string>(m_body);
}
void Payload::Release() noexcept
{
    // 空字符串赋值可能保留旧堆容量，直接销毁原正文。
    m_body.emplace<std::string>();
}
std::optional<storage::FileFailure> Payload::MakeHot()
{
    if (IsMemory()) {
        return std::nullopt;
    }
    // 先读完整内容；失败时文件仍由当前载荷拥有。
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
    m_body = std::move(bytes);
    return std::nullopt;
}
std::optional<storage::FileFailure> Payload::Spill(storage::FileStore& store)
{
    if (!IsMemory() || ByteSize() == 0) {
        return std::nullopt;
    }
    const auto bytes = MemoryBytes();
    auto begun = PayloadReceiver::Begin(bytes.size(), bytes.size(), store, PayloadResidence::kCold);
    if (const auto* failure = std::get_if<storage::FileFailure>(&begun)) {
        return *failure;
    }
    auto& receiver = std::get<PayloadReceiver>(begun);
    for (std::size_t offset = 0; offset < bytes.size();) {
        const auto count = std::min(kChunkBytes, bytes.size() - offset);
        if (auto failure = receiver.Write(bytes.substr(offset, count))) {
            return failure;
        }
        offset += count;
    }
    auto finished = receiver.Finish();
    if (const auto* failure = std::get_if<storage::FileFailure>(&finished)) {
        return *failure;
    }
    *this = std::get<Payload>(std::move(finished));
    return std::nullopt;
}

bool Payload::Read(std::size_t offset, char* buffer, std::size_t length, std::size_t& bytesRead, std::string& error)
    const
{
    bytesRead = 0;
    if (offset > ByteSize() || (length != 0 && !buffer)) {
        error = "载荷读取参数无效";
        return false;
    }
    if (const auto* file = std::get_if<storage::FileLease>(&m_body)) {
        return file->Read(offset, buffer, length, bytesRead, error);
    }
    const auto bytes = MemoryBytes();
    bytesRead = std::min(length, bytes.size() - offset);
    if (bytesRead != 0) {
        std::copy_n(bytes.data() + offset, bytesRead, buffer);
    }
    return true;
}
std::variant<std::string, storage::FileFailure> Payload::TakeBytes(std::size_t maxBytes) &&
{
    if (ByteSize() > maxBytes) {
        return storage::FileFailure{storage::FileCode::kCapacity, "载荷超过读取长度上限"};
    }
    if (auto failure = MakeHot()) {
        return *failure;
    }
    if (auto* bytes = std::get_if<std::string>(&m_body)) {
        return std::exchange(*bytes, {});
    }
    std::string bytes(MemoryBytes());
    Release();
    return bytes;
}

PayloadReceiver::PayloadReceiver(std::size_t length)
    : m_length(length)
{
}
PayloadReceiver PayloadReceiver::BeginExternal(std::size_t length, ExternalBuffer buffer)
{
    if (!buffer.owner || !buffer.append || !buffer.view) {
        throw std::invalid_argument("外部接收缓冲缺少拥有者或操作");
    }
    PayloadReceiver result(length);
    result.m_body.emplace<ExternalBuffer>(std::move(buffer));
    return result;
}
PayloadReceiver::PayloadReceiver(PayloadReceiver&& other) noexcept
    : m_length(other.m_length)
    , m_received(other.m_received)
    , m_body(std::move(other.m_body))
{
    other.m_body = std::monostate{};
}
PayloadReceiver& PayloadReceiver::operator=(PayloadReceiver&& other) noexcept
{
    if (this != &other) {
        m_body.emplace<std::monostate>();
        m_length = other.m_length;
        m_received = other.m_received;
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
    std::size_t length, std::size_t maxBytes, storage::FileStore& store, PayloadResidence residence
)
{
    if (length > maxBytes) {
        return storage::FileFailure{storage::FileCode::kCapacity, "接收载荷超过任务字节上限"};
    }
    PayloadReceiver receiver(length);
    if (length == 0 || residence == PayloadResidence::kHot) {
        std::get<std::string>(receiver.m_body).reserve(length);
        return receiver;
    }
    const auto objectId = GenerateUuidV4();
    if (auto failure = store.Reserve(objectId, length)) {
        return *failure;
    }
    try {
        auto started = store.BeginWrite(objectId, length);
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
        } else if (auto* external = std::get_if<ExternalBuffer>(&m_body)) {
            if (!external->append(external->owner.get(), bytes)) {
                return Fail({storage::FileCode::kStorageError, "外部正文接收失败"});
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

std::variant<PayloadReceiver, storage::FileFailure> PayloadReceiver::BeginMemory(
    std::size_t length, std::size_t maxBytes
)
{
    if (length > maxBytes) {
        return storage::FileFailure{storage::FileCode::kCapacity, "结果接收超过长度上限"};
    }
    PayloadReceiver receiver(length);
    try {
        std::get<std::string>(receiver.m_body).reserve(length);
    } catch (const std::exception&) {
        return storage::FileFailure{storage::FileCode::kCapacity, "无法分配完整结果接收缓冲"};
    }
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
            Payload payload(std::move(*memory));
            m_body = std::monostate{};
            return payload;
        }
        if (auto* external = std::get_if<ExternalBuffer>(&m_body)) {
            const auto bytes = external->view(external->owner.get());
            if (bytes.size() != m_length) {
                return Fail({storage::FileCode::kInvalidArgument, "外部正文长度不符"});
            }
            auto payload = Payload::AdoptMemory(bytes, std::move(external->owner));
            m_body = std::monostate{};
            return payload;
        }
        auto& writer = std::get<storage::FileWriter>(m_body);
        auto committed = writer.Commit();
        if (const auto* failure = std::get_if<storage::FileFailure>(&committed)) {
            return Fail(*failure);
        }
        auto taken = writer.TakeFile();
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

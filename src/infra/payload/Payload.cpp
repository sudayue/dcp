#include "Payload.h"

#include <algorithm>
#include <exception>
#include <limits>
#include <utility>

#include "infra/identity/Uuid.h"

namespace dcp::payload {
Payload::Payload(std::string bytes, memory::MemoryLease memory)
    : m_memory(std::move(memory))
    , m_body(std::move(bytes))
{
}
Payload::Payload(storage::FileLease file)
    : m_body(std::move(file))
{
}
Payload& Payload::operator=(Payload&& other) noexcept
{
    if (this != &other) {
        Release();
        m_memory = std::move(other.m_memory);
        m_body = std::move(other.m_body);
    }
    return *this;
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
const std::string& Payload::MemoryBytes() const
{
    return std::get<std::string>(m_body);
}
memory::MemoryLease Payload::TakeMemoryLease() noexcept
{
    return std::move(m_memory);
}
void Payload::Release() noexcept
{
    // 空字符串赋值可能保留旧堆容量；先销毁正文才能归还覆盖该缓冲的租约。
    m_body.emplace<std::string>();
    m_memory.Reset();
}
std::optional<storage::FileFailure> Payload::MakeHot(
    const std::shared_ptr<memory::MemoryBudget>& budget, memory::MemoryPriority priority
)
{
    if (IsMemory()) {
        if (budget && m_memory && !budget->Owns(m_memory)) {
            return storage::FileFailure{storage::FileCode::kInvalidArgument, "载荷租约不属于当前进程预算"};
        }
        if (m_memory && m_memory.Size() < MemoryBytes().capacity() + 1) {
            return storage::FileFailure{storage::FileCode::kInvalidArgument, "载荷内存租约未覆盖实际正文容量"};
        }
        if (!budget || m_memory) {
            return std::nullopt;
        }
        auto lease = budget->TryAcquire(MemoryBytes().capacity() + 1, priority);
        if (!lease) {
            return storage::FileFailure{storage::FileCode::kCapacity, "热载荷内存预算不足"};
        }
        m_memory = std::move(*lease);
        return std::nullopt;
    }
    memory::MemoryLease lease;
    if (budget) {
        const auto capacity = std::max(ByteSize(), std::string{}.capacity());
        auto acquired = budget->TryAcquire(capacity + 1, priority);
        if (!acquired) {
            return storage::FileFailure{storage::FileCode::kCapacity, "文件载荷升温预算不足"};
        }
        lease = std::move(*acquired);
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
    if (lease && !lease.Resize(bytes.capacity() + 1)) {
        return storage::FileFailure{storage::FileCode::kCapacity, "文件载荷实际内存超过升温预算"};
    }
    m_body = std::move(bytes);
    m_memory = std::move(lease);
    return std::nullopt;
}
std::optional<storage::FileFailure> Payload::Spill(storage::FileStore& store)
{
    if (!IsMemory() || ByteSize() == 0) {
        return std::nullopt;
    }
    const auto& bytes = MemoryBytes();
    const auto objectId = GenerateUuidV4();
    if (auto failure = store.Reserve(objectId, bytes.size())) {
        return failure;
    }
    auto begun = store.BeginWrite(objectId, bytes.size());
    if (const auto* failure = std::get_if<storage::FileFailure>(&begun)) {
        store.Release(objectId);
        return *failure;
    }
    auto writer = std::get<storage::FileWriter>(std::move(begun));
    for (std::size_t offset = 0; offset < bytes.size();) {
        const auto count = std::min(kChunkBytes, bytes.size() - offset);
        if (auto failure = writer.Write(std::string_view(bytes).substr(offset, count))) {
            return failure;
        }
        offset += count;
    }
    auto committed = writer.Commit();
    if (const auto* failure = std::get_if<storage::FileFailure>(&committed)) {
        return *failure;
    }
    auto taken = writer.TakeFile();
    if (const auto* failure = std::get_if<storage::FileFailure>(&taken)) {
        return *failure;
    }
    m_body = std::get<storage::FileLease>(std::move(taken));
    m_memory.Reset();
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
    if (auto failure = MakeHot({})) {
        return *failure;
    }
    return std::exchange(std::get<std::string>(m_body), {});
}

PayloadReceiver::PayloadReceiver(std::size_t length)
    : m_length(length)
{
}
PayloadReceiver::PayloadReceiver(PayloadReceiver&& other) noexcept
    : m_length(other.m_length)
    , m_received(other.m_received)
    , m_memory(std::move(other.m_memory))
    , m_body(std::move(other.m_body))
{
    other.m_body = std::monostate{};
}
PayloadReceiver& PayloadReceiver::operator=(PayloadReceiver&& other) noexcept
{
    if (this != &other) {
        m_body.emplace<std::monostate>();
        m_memory.Reset();
        m_length = other.m_length;
        m_received = other.m_received;
        m_body = std::move(other.m_body);
        m_memory = std::move(other.m_memory);
        other.m_body = std::monostate{};
    }
    return *this;
}
PayloadReceiver::~PayloadReceiver() = default;

storage::FileFailure PayloadReceiver::Fail(storage::FileFailure failure)
{
    m_body = failure;
    m_memory.Reset();
    return failure;
}

std::variant<PayloadReceiver, storage::FileFailure> PayloadReceiver::Begin(
    std::size_t length, std::size_t maxBytes, storage::FileStore& store,
    const std::shared_ptr<memory::MemoryBudget>& budget, PayloadResidence residence
)
{
    if (length > maxBytes) {
        return storage::FileFailure{storage::FileCode::kCapacity, "接收载荷超过任务字节上限"};
    }
    PayloadReceiver receiver(length);
    if (length == 0) {
        return receiver;
    }
    const auto initialCapacity = std::get<std::string>(receiver.m_body).capacity();
    // 空字符串 reserve 在 SSO 转堆时可能翻倍；申请前覆盖该增长，避免先分配再发现额度不足。
    const auto memoryCapacity = length > initialCapacity ? std::max(length, initialCapacity * 2) : initialCapacity;
    auto lease = budget && residence == PayloadResidence::kHot ? budget->TryAcquire(memoryCapacity + 1)
                                                               : std::optional<memory::MemoryLease>{};
    if (residence == PayloadResidence::kHot && (!budget || lease)) {
        receiver.m_memory = lease ? std::move(*lease) : memory::MemoryLease{};
        std::get<std::string>(receiver.m_body).reserve(length);
        if (!receiver.m_memory || receiver.m_memory.Resize(std::get<std::string>(receiver.m_body).capacity() + 1)) {
            return receiver;
        }
        // reserve 的增长策略可能大于请求长度；与初次预算不足相同，完整正文改由文件接收。
        receiver.m_body.emplace<std::string>();
        receiver.m_memory.Reset();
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
    std::size_t length, std::size_t maxBytes, const std::shared_ptr<memory::MemoryBudget>& budget
)
{
    if (!budget || length > maxBytes) {
        return storage::FileFailure{storage::FileCode::kCapacity, "结果接收缺少内存预算或超过长度上限"};
    }
    PayloadReceiver receiver(length);
    const auto initialCapacity = std::get<std::string>(receiver.m_body).capacity();
    const auto capacity = length > initialCapacity ? std::max(length, initialCapacity * 2) : initialCapacity;
    if (capacity == std::numeric_limits<std::size_t>::max()) {
        return storage::FileFailure{storage::FileCode::kCapacity, "结果接收长度无法计入内存预算"};
    }
    auto lease = budget->TryAcquire(capacity + 1);
    if (!lease) {
        return storage::FileFailure{storage::FileCode::kCapacity, "完整结果接收内存不足"};
    }
    receiver.m_memory = std::move(*lease);
    try {
        auto& bytes = std::get<std::string>(receiver.m_body);
        bytes.reserve(length);
        if (!receiver.m_memory.Resize(bytes.capacity() + 1)) {
            return storage::FileFailure{storage::FileCode::kCapacity, "结果缓冲实际容量超过内存预算"};
        }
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
            Payload payload(std::move(*memory), std::move(m_memory));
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

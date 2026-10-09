
#include "ProducerDataStore.h"

#include <condition_variable>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "infra/identity/Uuid.h"

namespace dcp::data {
namespace {
struct PublishedObject
{
    // 文件与读借用先退出，来源执行租约最后归还。
    std::shared_ptr<void> keepAlive;
    std::shared_ptr<BlobStore> storage;
    DataReference reference;
    DataTimePoint expiresAt;
    bool ready = false;
    std::optional<execution_contract::TaskScope> origin;
    ~PublishedObject() { storage->Release(reference.objectId); }
};
}  // namespace
struct DataObjectLease::Impl
{
    std::shared_ptr<PublishedObject> object;
    BlobLease file;
    DataTimePoint expiresAt;
    Impl(std::shared_ptr<PublishedObject> source, BlobLease borrowed, DataTimePoint expires)
        : object(std::move(source))
        , file(std::move(borrowed))
        , expiresAt(expires)
    {
    }
};
DataObjectLease::DataObjectLease(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}
DataObjectLease::~DataObjectLease() = default;
const DataReference& DataObjectLease::Reference() const
{
    return m_impl->object->reference;
}
bool DataObjectLease::Read(std::size_t offset, char* buffer, std::size_t length, std::size_t& read, std::string& error)
    const
{
    return m_impl->file.Read(offset, buffer, length, read, error);
}
struct ProducerDataStore::Impl
{
    std::string producerInstanceId;
    ProducerDataOptions options;
    std::shared_ptr<BlobStore> storage;
    mutable std::mutex mutex;
    std::map<std::string, std::shared_ptr<PublishedObject>> objects;
    std::map<std::string, std::shared_ptr<DataObjectLease>> leases;
    bool closed = false;
    std::mutex closeMutex;
    std::condition_variable condition;
    std::thread sweeper;
};
ProducerDataStore::ProducerDataStore(std::string producerInstanceId, ProducerDataOptions options)
    : m_impl(std::make_unique<Impl>())
{
    if (!IsValidUuid(producerInstanceId) || options.maxObjects == 0 || options.maxObjects > 65536 ||
        options.maxLeases == 0 || options.maxLeases > 65536) {
        throw std::invalid_argument("临时数据生产者与对象/租约上限无效");
    }
    options.storage.maxDownloads = options.maxLeases + 1;
    m_impl->producerInstanceId = std::move(producerInstanceId);
    m_impl->options = options;
    m_impl->storage = std::make_shared<BlobStore>(std::move(options.storage));
    m_impl->sweeper = std::thread([this] {
        std::unique_lock<std::mutex> lock(m_impl->mutex);
        while (!m_impl->closed) {
            m_impl->condition.wait_for(lock, std::chrono::milliseconds(20));
            lock.unlock();
            Sweep(DataTimePoint::clock::now());
            lock.lock();
        }
    });
}
ProducerDataStore::~ProducerDataStore()
{
    Close();
}
DataPublishResult ProducerDataStore::Publish(
    const execution_contract::ExecutionPayload& payload, std::string nodeInstanceId, DataTimePoint expiresAt,
    std::shared_ptr<void> keepAlive, std::optional<execution_contract::TaskScope> origin
)
{
    const auto now = DataTimePoint::clock::now();
    Sweep(now);
    if (!IsValidUuid(nodeInstanceId) || expiresAt <= now || payload.InlineData().empty()) {
        return BlobFailure{BlobCode::kInvalidArgument, "临时数据发布身份、期限或内容非法"};
    }
    auto object = std::make_shared<PublishedObject>();
    object->keepAlive = std::move(keepAlive);
    object->storage = m_impl->storage;
    object->reference = {std::move(nodeInstanceId), m_impl->producerInstanceId, GenerateUuidV4(),   payload.schemaId,
                         payload.schemaVersion,     payload.encoding,           payload.ByteSize(), {}};
    object->expiresAt = expiresAt;
    object->origin = std::move(origin);
    const auto& id = object->reference.objectId;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->closed || m_impl->objects.size() >= m_impl->options.maxObjects) {
            return BlobFailure{BlobCode::kCapacity, "临时数据发布已关闭或对象容量不足"};
        }
        m_impl->objects.emplace(id, object);
    }
    auto failure = m_impl->storage->Reserve(id, payload.ByteSize());
    std::string error;
    if (!failure && !m_impl->storage->Publish(id, payload.InlineData(), error)) {
        failure = BlobFailure{BlobCode::kStorageError, std::move(error)};
    }
    if (!failure) {
        auto borrowed = m_impl->storage->Acquire(id);
        if (auto* lease = std::get_if<BlobLease>(&borrowed)) {
            object->reference.sha256 = lease->Sha256();
        } else {
            failure = std::get<BlobFailure>(std::move(borrowed));
        }
    }
    if (!failure) {
        if (auto invalid = ValidateReference(object->reference)) {
            failure = BlobFailure{BlobCode::kInvalidArgument, std::move(*invalid)};
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->objects.find(id);
        if (failure || m_impl->closed || found == m_impl->objects.end() || found->second != object ||
            DataTimePoint::clock::now() >= expiresAt) {
            if (found != m_impl->objects.end() && found->second == object) {
                m_impl->objects.erase(found);
            }
            return failure.value_or(BlobFailure{BlobCode::kNotReady, "临时数据发布已撤销或到期"});
        }
        object->ready = true;
    }
    return object->reference;
}
std::optional<BlobFailure> ProducerDataStore::Externalize(
    execution_contract::ExecutionPayload& payload, std::string nodeInstanceId, DataTimePoint expiresAt,
    std::shared_ptr<void> keepAlive, std::optional<execution_contract::TaskScope> origin
)
{
    if (const auto* reference = payload.Reference()) {
        if (ValidateReference(*reference) || reference->schemaId != payload.schemaId ||
            reference->schemaVersion != payload.schemaVersion || reference->encoding != payload.encoding) {
            return BlobFailure{BlobCode::kInvalidArgument, "现有DataRef与载荷合同不一致"};
        }
        return std::nullopt;
    }
    if (payload.ByteSize() <= kInlineBytes) {
        return std::nullopt;
    }
    auto published = Publish(payload, std::move(nodeInstanceId), expiresAt, std::move(keepAlive), std::move(origin));
    if (auto* failure = std::get_if<BlobFailure>(&published)) {
        return std::move(*failure);
    }
    payload.body = std::get<DataReference>(std::move(published));
    return std::nullopt;
}

std::optional<DataReference> ProducerDataStore::Describe(const DataReference& reference)
{
    Sweep(DataTimePoint::clock::now());
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->objects.find(reference.objectId);
    if (m_impl->closed || found == m_impl->objects.end() || !found->second->ready ||
        !(found->second->reference == reference)) {
        return std::nullopt;
    }
    return found->second->reference;
}
DataAcquireResult ProducerDataStore::Acquire(const DataReference& reference, DataTimePoint expiresAt)
{
    const auto now = DataTimePoint::clock::now();
    Sweep(now);
    if (expiresAt <= now) {
        return BlobFailure{BlobCode::kNotFound, "获取数据前期限已到"};
    }
    std::shared_ptr<PublishedObject> object;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->objects.find(reference.objectId);
        if (m_impl->closed || found == m_impl->objects.end() || !found->second->ready ||
            !(found->second->reference == reference)) {
            return BlobFailure{BlobCode::kNotFound, "生产者对象未Ready、已失效或描述不匹配"};
        }
        if (m_impl->leases.size() >= m_impl->options.maxLeases) {
            return BlobFailure{BlobCode::kCapacity, "临时数据租约容量已满"};
        }
        object = found->second;
    }
    auto borrowed = m_impl->storage->Acquire(reference.objectId);
    if (auto* failure = std::get_if<BlobFailure>(&borrowed)) {
        return std::move(*failure);
    }
    auto lease = std::shared_ptr<DataObjectLease>(new DataObjectLease(
        std::make_unique<DataObjectLease::Impl>(object, std::get<BlobLease>(std::move(borrowed)), expiresAt)
    ));
    const auto leaseId = GenerateUuidV4();
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->objects.find(reference.objectId);
        if (m_impl->closed || found == m_impl->objects.end() || found->second != object ||
            m_impl->leases.size() >= m_impl->options.maxLeases) {
            return BlobFailure{BlobCode::kNotReady, "获取期间发布已撤销或租约容量已满"};
        }
        m_impl->leases.emplace(leaseId, std::move(lease));
    }
    return leaseId;
}
std::shared_ptr<DataObjectLease> ProducerDataStore::Borrow(const DataReference& reference, const std::string& leaseId)
{
    Sweep(DataTimePoint::clock::now());
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->leases.find(leaseId);
    if (m_impl->closed || found == m_impl->leases.end() || !(found->second->Reference() == reference)) {
        return {};
    }
    return found->second;
}
bool ProducerDataStore::Release(const DataReference& reference, const std::string& leaseId)
{
    std::shared_ptr<DataObjectLease> removed;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->leases.find(leaseId);
    if (found == m_impl->leases.end() || !(found->second->Reference() == reference)) {
        return false;
    }
    removed = std::move(found->second);
    m_impl->leases.erase(found);
    return true;
}
bool ProducerDataStore::ReleaseSource(const DataReference& reference)
{
    std::shared_ptr<PublishedObject> removed;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->objects.find(reference.objectId);
    if (found == m_impl->objects.end() || !found->second->ready || !(found->second->reference == reference)) {
        return false;
    }
    removed = std::move(found->second);
    m_impl->objects.erase(found);
    return true;
}
void ProducerDataStore::Cancel(const std::function<bool(const execution_contract::TaskScope&)>& matches)
{
    std::vector<std::shared_ptr<PublishedObject>> objects;
    std::vector<std::shared_ptr<DataObjectLease>> leases;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    for (auto current = m_impl->objects.begin(); current != m_impl->objects.end();) {
        const auto& origin = current->second->origin;
        if (origin && matches(*origin)) {
            objects.push_back(std::move(current->second));
            current = m_impl->objects.erase(current);
        } else {
            ++current;
        }
    }
    for (auto current = m_impl->leases.begin(); current != m_impl->leases.end();) {
        const auto& origin = current->second->m_impl->object->origin;
        if (origin && matches(*origin)) {
            leases.push_back(std::move(current->second));
            current = m_impl->leases.erase(current);
        } else {
            ++current;
        }
    }
}
void ProducerDataStore::CancelScope(const execution_contract::TaskScope& scope)
{
    Cancel([&scope](const auto& origin) { return origin == scope; });
}
void ProducerDataStore::CancelRoot(const std::string& rootTaskId)
{
    Cancel([&rootTaskId](const auto& origin) { return origin.rootTaskId == rootTaskId; });
}
void ProducerDataStore::Sweep(DataTimePoint now)
{
    std::vector<std::shared_ptr<DataObjectLease>> leases;
    std::vector<std::shared_ptr<PublishedObject>> objects;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    for (auto current = m_impl->leases.begin(); current != m_impl->leases.end();) {
        if (current->second->m_impl->expiresAt <= now) {
            leases.push_back(std::move(current->second));
            current = m_impl->leases.erase(current);
        } else {
            ++current;
        }
    }
    for (auto current = m_impl->objects.begin(); current != m_impl->objects.end();) {
        if (current->second->expiresAt <= now) {
            objects.push_back(std::move(current->second));
            current = m_impl->objects.erase(current);
        } else {
            ++current;
        }
    }
}
void ProducerDataStore::Close()
{
    std::lock_guard<std::mutex> stopping(m_impl->closeMutex);
    decltype(m_impl->objects) objects;
    decltype(m_impl->leases) leases;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        m_impl->closed = true;
        objects.swap(m_impl->objects);
        leases.swap(m_impl->leases);
        m_impl->condition.notify_all();
    }
    if (m_impl->sweeper.joinable()) {
        m_impl->sweeper.join();
    }
}
ProducerDataSnapshot ProducerDataStore::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return {m_impl->storage->Snapshot(), m_impl->objects.size(), m_impl->leases.size(), m_impl->closed};
}
}  // namespace dcp::data

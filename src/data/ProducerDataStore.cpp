#include "ProducerDataStore.h"

#include <condition_variable>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "infra/identity/Uuid.h"

namespace dcp::data {
namespace {
/** 发布登记只授予新获取；对象及来源资源由既有租约继续共享。 */
struct PublishedObject
{
    // 文件和读借用先退出，来源执行租约最后归还。
    std::shared_ptr<void> keepAlive;
    std::shared_ptr<BlobStore> storage;
    DataReference reference;
    DataTimePoint expiresAt;
    std::optional<DataOrigin> origin;
    bool ready = false;
    ~PublishedObject() { storage->Release(reference.objectId); }
    bool CanAcquire(const DataReference& expected, DataTimePoint now) const noexcept
    {
        return ready && reference == expected && now < expiresAt;
    }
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
    using Expiries = std::set<std::pair<DataTimePoint, std::string>>;
    struct ObjectRecord
    {
        std::shared_ptr<PublishedObject> object;
        Expiries::iterator expiry;
    };
    struct LeaseRecord
    {
        std::shared_ptr<DataObjectLease> lease;
        Expiries::iterator expiry;
    };
    struct TaskData
    {
        std::set<std::string> objects;
        std::set<std::string> leases;
    };
    using Objects = std::map<std::string, ObjectRecord>;
    using Leases = std::map<std::string, LeaseRecord>;

    /** 调用者持有 mutex；登记及全部索引一起建立，分配失败回滚。 */
    bool RegisterObject(const std::shared_ptr<PublishedObject>& object)
    {
        const auto& id = object->reference.objectId;
        const auto [record, inserted] = objects.emplace(id, ObjectRecord{object, objectExpiries.end()});
        if (!inserted) {
            return false;
        }
        try {
            record->second.expiry = objectExpiries.emplace(object->expiresAt, id).first;
            if (const auto& origin = object->origin; origin) {
                tasks[origin->taskId].objects.emplace(id);
            }
        } catch (...) {
            UnregisterObject(record);
            throw;
        }
        return true;
    }
    bool RegisterLease(const std::string& id, const std::shared_ptr<DataObjectLease>& lease)
    {
        const auto [record, inserted] = leases.emplace(id, LeaseRecord{lease, leaseExpiries.end()});
        if (!inserted) {
            return false;
        }
        try {
            record->second.expiry = leaseExpiries.emplace(lease->m_impl->expiresAt, id).first;
            if (const auto& origin = lease->m_impl->object->origin; origin) {
                tasks[origin->taskId].leases.emplace(id);
            }
        } catch (...) {
            UnregisterLease(record);
            throw;
        }
        return true;
    }
    /** 调用者先保留共享所有者，确保资源在 mutex 外析构；按迭代器移除不再分配。 */
    void UnregisterObject(Objects::iterator record)
    {
        if (const auto& origin = record->second.object->origin; origin) {
            const auto task = tasks.find(origin->taskId);
            if (task != tasks.end()) {
                task->second.objects.erase(record->first);
                if (task->second.objects.empty() && task->second.leases.empty()) {
                    tasks.erase(task);
                }
            }
        }
        if (record->second.expiry != objectExpiries.end()) {
            objectExpiries.erase(record->second.expiry);
        }
        objects.erase(record);
    }
    void UnregisterLease(Leases::iterator record)
    {
        if (const auto& origin = record->second.lease->m_impl->object->origin; origin) {
            const auto task = tasks.find(origin->taskId);
            if (task != tasks.end()) {
                task->second.leases.erase(record->first);
                if (task->second.objects.empty() && task->second.leases.empty()) {
                    tasks.erase(task);
                }
            }
        }
        if (record->second.expiry != leaseExpiries.end()) {
            leaseExpiries.erase(record->second.expiry);
        }
        leases.erase(record);
    }

    std::string producerInstanceId;
    ProducerDataOptions options;
    std::shared_ptr<BlobStore> storage;
    mutable std::mutex mutex;
    Objects objects;
    Leases leases;
    // 索引只拥有 ID；期限互不截短，发布权退出不删除仍登记的租约归属。
    Expiries objectExpiries;
    Expiries leaseExpiries;
    std::map<std::string, TaskData> tasks;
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
    // 正式获取租约之外，发布者短暂借用一个文件租约取得已校验摘要。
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
    std::shared_ptr<void> keepAlive, std::optional<DataOrigin> origin
)
{
    const auto* inlinePayload = payload.Inline();
    if (!inlinePayload) {
        return BlobFailure{BlobCode::kInvalidArgument, "临时数据发布必须提供 inline 字节"};
    }
    Sweep(DataTimePoint::clock::now());
    if (!IsValidUuid(nodeInstanceId) || inlinePayload->bytes.empty()) {
        return BlobFailure{BlobCode::kInvalidArgument, "临时数据发布身份、期限或内容非法"};
    }
    DataReference reference{std::move(nodeInstanceId), m_impl->producerInstanceId,
                            GenerateUuidV4(),          payload.SchemaId(),
                            payload.SchemaVersion(),   payload.Encoding(),
                            payload.ByteSize(),        {}};
    auto object = std::make_shared<PublishedObject>();
    object->keepAlive = std::move(keepAlive);
    object->storage = m_impl->storage;
    object->reference = reference;
    object->expiresAt = expiresAt;
    object->origin = std::move(origin);
    const auto& id = object->reference.objectId;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (expiresAt <= DataTimePoint::clock::now()) {
            return BlobFailure{BlobCode::kInvalidArgument, "临时数据发布身份、期限或内容非法"};
        }
        if (m_impl->closed || m_impl->objects.size() >= m_impl->options.maxObjects) {
            return BlobFailure{BlobCode::kCapacity, "临时数据发布已关闭或对象容量不足"};
        }
        if (!m_impl->RegisterObject(object)) {
            return BlobFailure{BlobCode::kDuplicate, "临时数据对象身份重复"};
        }
    }
    try {
        auto failure = m_impl->storage->Reserve(id, payload.ByteSize());
        std::string error;
        if (!failure && !m_impl->storage->Publish(id, payload.InlineData(), error)) {
            failure = BlobFailure{BlobCode::kStorageError, std::move(error)};
        }
        if (!failure) {
            auto borrowed = m_impl->storage->Acquire(id);
            if (auto* lease = std::get_if<BlobLease>(&borrowed)) {
                reference.sha256 = lease->Sha256();
            } else {
                failure = std::get<BlobFailure>(std::move(borrowed));
            }
        }
        if (!failure) {
            if (auto invalid = ValidateReference(reference)) {
                failure = BlobFailure{BlobCode::kInvalidArgument, std::move(*invalid)};
            }
        }
        {
            std::lock_guard<std::mutex> lock(m_impl->mutex);
            const auto found = m_impl->objects.find(id);
            if (failure || m_impl->closed || found == m_impl->objects.end() || found->second.object != object ||
                DataTimePoint::clock::now() >= expiresAt) {
                if (found != m_impl->objects.end() && found->second.object == object) {
                    m_impl->UnregisterObject(found);
                }
                return failure.value_or(BlobFailure{BlobCode::kNotReady, "临时数据发布已撤销或到期"});
            }
            // 在当前登记的同一锁内一次提交完整描述；Ready 后不再修改。
            object->reference.sha256 = std::move(reference.sha256);
            object->ready = true;
        }
        return object->reference;
    } catch (...) {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->objects.find(id);
        if (found != m_impl->objects.end() && found->second.object == object) {
            m_impl->UnregisterObject(found);
        }
        throw;
    }
}
std::optional<BlobFailure> ProducerDataStore::Externalize(
    execution_contract::ExecutionPayload& payload, std::string nodeInstanceId, DataTimePoint expiresAt,
    std::shared_ptr<void> keepAlive, std::optional<DataOrigin> origin
)
{
    if (const auto* reference = payload.Reference()) {
        if (auto invalid = ValidateReference(*reference)) {
            return BlobFailure{BlobCode::kInvalidArgument, std::move(*invalid)};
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
    payload.Externalize(std::get<DataReference>(std::move(published)));
    return std::nullopt;
}
std::optional<DataReference> ProducerDataStore::Describe(const DataReference& reference)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->objects.find(reference.objectId);
    if (m_impl->closed || found == m_impl->objects.end() ||
        !found->second.object->CanAcquire(reference, DataTimePoint::clock::now())) {
        return std::nullopt;
    }
    return found->second.object->reference;
}
DataAcquireResult ProducerDataStore::Acquire(const DataReference& reference, DataTimePoint expiresAt)
{
    // 准入前回收到期登记；访问正确性仍由每次取得锁后的目标期限判断保证。
    Sweep(DataTimePoint::clock::now());
    std::shared_ptr<PublishedObject> object;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto now = DataTimePoint::clock::now();
        if (expiresAt <= now) {
            return BlobFailure{BlobCode::kNotFound, "获取数据前期限已到"};
        }
        const auto found = m_impl->objects.find(reference.objectId);
        if (m_impl->closed || found == m_impl->objects.end() || !found->second.object->CanAcquire(reference, now)) {
            return BlobFailure{BlobCode::kNotFound, "生产者对象未Ready、已失效或描述不匹配"};
        }
        if (m_impl->leases.size() >= m_impl->options.maxLeases) {
            return BlobFailure{BlobCode::kCapacity, "临时数据租约容量已满"};
        }
        object = found->second.object;
    }
    auto borrowed = m_impl->storage->Acquire(reference.objectId);
    if (auto* failure = std::get_if<BlobFailure>(&borrowed)) {
        return std::move(*failure);
    }
    auto lease = std::shared_ptr<DataObjectLease>(new DataObjectLease(
        std::make_unique<DataObjectLease::Impl>(object, std::get<BlobLease>(std::move(borrowed)), expiresAt)
    ));
    // 返回值的分配先于登记；登记后移动返回，不因 ID 复制失败遗留租约。
    DataAcquireResult acquired(GenerateUuidV4());
    const auto& leaseId = std::get<std::string>(acquired);
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto now = DataTimePoint::clock::now();
        const auto found = m_impl->objects.find(reference.objectId);
        // 底层存储同步边界之后，重新核对发布权及两个期限；租约允许晚于发布期限。
        if (m_impl->closed || found == m_impl->objects.end() || found->second.object != object ||
            !object->CanAcquire(reference, now) || expiresAt <= now ||
            m_impl->leases.size() >= m_impl->options.maxLeases) {
            return BlobFailure{BlobCode::kNotReady, "获取期间发布已撤销、期限已到或租约容量已满"};
        }
        if (!m_impl->RegisterLease(leaseId, lease)) {
            return BlobFailure{BlobCode::kDuplicate, "临时数据租约身份重复"};
        }
    }
    return acquired;
}
std::shared_ptr<DataObjectLease> ProducerDataStore::Borrow(const DataReference& reference, const std::string& leaseId)
{
    std::shared_ptr<DataObjectLease> removed;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->leases.find(leaseId);
    if (m_impl->closed || found == m_impl->leases.end() || found->second.lease->Reference() != reference) {
        return {};
    }
    if (found->second.lease->m_impl->expiresAt <= DataTimePoint::clock::now()) {
        removed = found->second.lease;
        m_impl->UnregisterLease(found);
        return {};
    }
    return found->second.lease;
}
bool ProducerDataStore::Release(const DataReference& reference, const std::string& leaseId)
{
    std::shared_ptr<DataObjectLease> removed;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->leases.find(leaseId);
    if (found == m_impl->leases.end() || found->second.lease->Reference() != reference) {
        return false;
    }
    removed = found->second.lease;
    m_impl->UnregisterLease(found);
    return true;
}
bool ProducerDataStore::ReleaseSource(const DataReference& reference)
{
    std::shared_ptr<PublishedObject> removed;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->objects.find(reference.objectId);
    if (found == m_impl->objects.end() || !found->second.object->ready ||
        found->second.object->reference != reference) {
        return false;
    }
    removed = found->second.object;
    m_impl->UnregisterObject(found);
    return true;
}
void ProducerDataStore::Cancel(const std::function<bool(const DataOrigin&)>& matches)
{
    std::vector<std::shared_ptr<PublishedObject>> objects;
    std::vector<std::shared_ptr<DataObjectLease>> leases;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    for (auto current = m_impl->objects.begin(); current != m_impl->objects.end();) {
        const auto& origin = current->second.object->origin;
        if (origin && matches(*origin)) {
            objects.push_back(current->second.object);
            m_impl->UnregisterObject(current++);
        } else {
            ++current;
        }
    }
    for (auto current = m_impl->leases.begin(); current != m_impl->leases.end();) {
        const auto& origin = current->second.lease->m_impl->object->origin;
        if (origin && matches(*origin)) {
            leases.push_back(current->second.lease);
            m_impl->UnregisterLease(current++);
        } else {
            ++current;
        }
    }
}
void ProducerDataStore::CancelTask(const std::string& taskId)
{
    std::vector<std::shared_ptr<PublishedObject>> objects;
    std::vector<std::shared_ptr<DataObjectLease>> leases;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    while (true) {
        const auto task = m_impl->tasks.find(taskId);
        if (task == m_impl->tasks.end()) {
            break;
        }
        if (!task->second.objects.empty()) {
            const auto found = m_impl->objects.find(*task->second.objects.begin());
            objects.push_back(found->second.object);
            m_impl->UnregisterObject(found);
        } else {
            const auto found = m_impl->leases.find(*task->second.leases.begin());
            leases.push_back(found->second.lease);
            m_impl->UnregisterLease(found);
        }
    }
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
    while (!m_impl->leaseExpiries.empty() && m_impl->leaseExpiries.begin()->first <= now) {
        const auto found = m_impl->leases.find(m_impl->leaseExpiries.begin()->second);
        leases.push_back(found->second.lease);
        m_impl->UnregisterLease(found);
    }
    while (!m_impl->objectExpiries.empty() && m_impl->objectExpiries.begin()->first <= now) {
        const auto found = m_impl->objects.find(m_impl->objectExpiries.begin()->second);
        objects.push_back(found->second.object);
        m_impl->UnregisterObject(found);
    }
}
void ProducerDataStore::Close()
{
    std::lock_guard<std::mutex> stopping(m_impl->closeMutex);
    Impl::Objects objects;
    Impl::Leases leases;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        m_impl->closed = true;
        objects.swap(m_impl->objects);
        leases.swap(m_impl->leases);
        m_impl->objectExpiries.clear();
        m_impl->leaseExpiries.clear();
        m_impl->tasks.clear();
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

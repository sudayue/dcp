/** @brief 当前生产者托管的临时对象；发布权、获取租约与物理文件分别拥有。 */
#ifndef DCP_DATA_PRODUCER_DATA_STORE_H
#define DCP_DATA_PRODUCER_DATA_STORE_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>

#include "BlobStore.h"
#include "DataFailure.h"
#include "contracts/PayloadContract.h"

namespace dcp::data {
struct ProducerDataOptions
{
    BlobStoreOptions storage;
    std::size_t maxObjects = 65536;
    std::size_t maxLeases = 65536;
};
/** @brief 临时数据的业务归属，不携带执行授权或进程快照。 */
struct DataOrigin
{
    std::string rootTaskId;
    std::string taskId;
};
class DataObjectLease final
{
public:
    ~DataObjectLease();
    const DataReference& Reference() const;
    bool Read(std::size_t offset, char* buffer, std::size_t length, std::size_t& read, std::string& error) const;

private:
    friend class ProducerDataStore;
    struct Impl;
    explicit DataObjectLease(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};
using DataPublishResult = std::variant<DataReference, BlobFailure>;
using DataAcquireResult = std::variant<std::string, DataFailure>;
struct ProducerDataSnapshot
{
    BlobStoreSnapshot storage;
    std::size_t objects = 0;
    std::size_t leases = 0;
    bool closed = false;
};

enum class DataPublishMode
{
    kReadOnly,
    kDelegateConsumption,
};
enum class DataConsumeResult
{
    kConsumed,
    kAlreadyAbsent,
};

class ProducerDataStore final
{
public:
    ProducerDataStore(std::string producerInstanceId, ProducerDataOptions options);
    ~ProducerDataStore();
    ProducerDataStore(const ProducerDataStore&) = delete;
    ProducerDataStore& operator=(const ProducerDataStore&) = delete;
    /** @brief 发布只读引用；仅接受非空 inline 字节，引用输入返回 kInvalidArgument，写入校验后一次提交 Ready。
     * keepAlive 覆盖来源任务真实退出，最后一个借用退出后才销毁；异常撤销本次登记及索引。
     */
    DataPublishResult Publish(
        const execution_contract::ExecutionPayload& payload, std::string nodeInstanceId,
        std::chrono::steady_clock::time_point expiresAt, std::shared_ptr<void> keepAlive = {},
        std::optional<DataOrigin> origin = std::nullopt
    );
    /** @brief 超过inline阈值时发布并转移为引用；既有引用仅校验，不在中间节点重编码。 */
    std::optional<BlobFailure> Externalize(
        execution_contract::ExecutionPayload& payload, std::string nodeInstanceId,
        std::chrono::steady_clock::time_point expiresAt, std::shared_ptr<void> keepAlive = {},
        std::optional<DataOrigin> origin = std::nullopt, DataPublishMode mode = DataPublishMode::kReadOnly
    );
    /** @brief 只描述未到发布期限的 Ready 对象；不依赖后台清理是否已完成。 */
    std::optional<DataReference> Describe(const DataReference& reference);
    /** @brief 获取前及底层存储借用后复核两个期限；租约期限允许晚于发布期限。 */
    DataAcquireResult Acquire(const DataReference& reference, std::chrono::steady_clock::time_point expiresAt);
    /** @brief 返回拥有的借用；释放/到期不截断已经开始的分块读取。 */
    std::shared_ptr<DataObjectLease> Borrow(const DataReference& reference, const std::string& leaseId);
    bool Release(const DataReference& reference, const std::string& leaseId);
    /** @brief 校验显式消费凭证后撤销发布权；重复确认幂等，既有读取继续持有资源。 */
    std::variant<DataConsumeResult, DataFailure> Consume(DataConsumption consumption);
    /** @brief 删除发布者持有权；已获取租约仍可读，新获取明确失败。 */
    bool ReleaseSource(const DataReference& reference);
    /** @brief 已验证取消入口按任务索引撤销发布权及获取租约；在途 Read 借用正常结束。 */
    void CancelTask(const std::string& taskId);
    /** @brief 单次扫描撤销根归属；不决定任务权限，也不记录取消后的准入墓碑。 */
    void CancelRoot(const std::string& rootTaskId);
    /** @brief 根据对象/租约各自的有序期限索引回收，到期不截断已经借出的读取。 */
    void Sweep(std::chrono::steady_clock::time_point now);
    /** @brief 关闭新获取并撤销发布权；在途Read拥有的借用可以结束，所有回调在锁外销毁。 */
    void Close();
    ProducerDataSnapshot Snapshot() const;

private:
    struct Impl;
    DataPublishResult PublishObject(
        const execution_contract::ExecutionPayload& payload, std::string nodeInstanceId,
        std::chrono::steady_clock::time_point expiresAt, std::shared_ptr<void> keepAlive,
        std::optional<DataOrigin> origin, DataPublishMode mode
    );
    void Cancel(const std::function<bool(const DataOrigin&)>& matches);
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp::data
#endif

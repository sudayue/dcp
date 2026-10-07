/** @brief 当前生产者托管的临时对象；发布权、获取租约与物理文件分别拥有。 */
#ifndef DCP_COMMON_DATA_RUNTIME_PRODUCER_DATA_STORE_H
#define DCP_COMMON_DATA_RUNTIME_PRODUCER_DATA_STORE_H

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <variant>

#include "BlobStore.h"
#include "common/Data/core/DataReference.h"
#include "common/Execution/ExecutionPayload.h"
#include "common/Execution/TaskScope.h"

namespace dcp::data {
using DataTimePoint = std::chrono::steady_clock::time_point;
struct ProducerDataOptions
{
    BlobStoreOptions storage;
    std::size_t maxObjects = 65536;
    std::size_t maxLeases = 65536;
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
using DataAcquireResult = std::variant<std::string, BlobFailure>;
struct ProducerDataSnapshot
{
    BlobStoreSnapshot storage;
    std::size_t objects = 0;
    std::size_t leases = 0;
    bool closed = false;
};

class ProducerDataStore final
{
public:
    ProducerDataStore(std::string producerInstanceId, ProducerDataOptions options);
    ~ProducerDataStore();
    ProducerDataStore(const ProducerDataStore&) = delete;
    ProducerDataStore& operator=(const ProducerDataStore&) = delete;
    /** @brief 输入在返回前写入并校验；keepAlive覆盖来源任务真实退出，最后一个借用退出后才销毁。 */
    DataPublishResult Publish(
        const execution_contract::ExecutionPayload& payload, std::string nodeInstanceId, DataTimePoint expiresAt,
        std::shared_ptr<void> keepAlive = {}, std::optional<execution_contract::TaskScope> origin = std::nullopt
    );
    /** @brief 超过inline阈值时发布并转移为引用；既有引用仅校验，不在中间节点重编码。 */
    std::optional<BlobFailure> Externalize(
        execution_contract::ExecutionPayload& payload, std::string nodeInstanceId, DataTimePoint expiresAt,
        std::shared_ptr<void> keepAlive = {}, std::optional<execution_contract::TaskScope> origin = std::nullopt
    );
    std::optional<DataReference> Describe(const DataReference& reference);
    DataAcquireResult Acquire(const DataReference& reference, DataTimePoint expiresAt);
    /** @brief 返回拥有的借用；释放/到期不截断已经开始的分块读取。 */
    std::shared_ptr<DataObjectLease> Borrow(const DataReference& reference, const std::string& leaseId);
    bool Release(const DataReference& reference, const std::string& leaseId);
    /** @brief 删除发布者持有权；已获取租约仍可读，新获取明确失败。 */
    bool ReleaseSource(const DataReference& reference);
    /** @brief 已验证取消入口撤销该准确scope/根拥有的对象及空闲租约；在途Read借用正常结束。 */
    void CancelScope(const execution_contract::TaskScope& scope);
    void CancelRoot(const std::string& rootTaskId);
    void Sweep(DataTimePoint now);
    /** @brief 关闭新获取并撤销发布权；在途Read拥有的借用可以结束，所有回调在锁外销毁。 */
    void Close();
    ProducerDataSnapshot Snapshot() const;

private:
    struct Impl;
    void Cancel(const std::function<bool(const execution_contract::TaskScope&)>& matches);
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp::data
#endif

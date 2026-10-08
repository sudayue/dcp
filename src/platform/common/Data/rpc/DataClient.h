/** @brief 从已验证登记直取分块数据；客户端不接纳引用中携带的端点或路径。 */
#ifndef DCP_COMMON_DATA_RPC_DATA_CLIENT_H
#define DCP_COMMON_DATA_RPC_DATA_CLIENT_H

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>

#include "common/Data/runtime/DataReadLease.h"
#include "common/Data/runtime/ProducerDataStore.h"

namespace dcp::data {
struct DataClientSnapshot
{
    std::size_t activeTransfers = 0;
    std::uint64_t bytesRead = 0;
    bool closed = false;
};
class DataClient final
{
public:
    explicit DataClient(std::string resolverEndpoint, std::size_t maxTransfers = kConcurrentTransfers);
    ~DataClient();
    DataClient(const DataClient&) = delete;
    DataClient& operator=(const DataClient&) = delete;
    DataReadResult Acquire(
        const DataReference& reference, const std::string& resolverInstanceId, DataTimePoint deadline,
        std::function<bool()> stopRequested = {}
    );
    /** @brief 在同一剩余期限内获取全部拥有数据并核对长度和摘要；失败归还真实租约。 */
    std::variant<execution_contract::ExecutionPayload, DataFailure> Materialize(
        execution_contract::ExecutionPayload payload, const std::string& resolverInstanceId, DataTimePoint deadline,
        std::function<bool()> stopRequested = {}
    );
    void Close();
    bool WaitDrained(std::chrono::milliseconds timeout);
    DataClientSnapshot Snapshot() const;
    /** @brief 执行节点向控制登记代理；只返回登记解析结果，调用不传任何对象字节。 */
    static std::optional<std::string> ResolveProducer(
        const std::string& resolverEndpoint, const std::string& resolverInstanceId, const DataReference& reference,
        DataTimePoint deadline, std::string& error
    );

private:
    struct ReadSession;
    struct State;
    std::shared_ptr<State> m_state;
};
}  // namespace dcp::data
#endif

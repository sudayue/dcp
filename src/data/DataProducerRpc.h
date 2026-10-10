/** @brief 数据RPC适配；业务与登记实现不进入通用数据模块。 */
#ifndef DCP_DATA_DATA_PRODUCER_RPC_H
#define DCP_DATA_DATA_PRODUCER_RPC_H

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

#include "DataOptions.h"
#include "ProducerDataStore.h"
#include "data_v6.pb.h"

namespace dcp::data {
/** @brief 数据生产者 RPC 自身的通信快照；存储及客户端由各自对象提供。 */
struct DataProducerRpcSnapshot
{
    std::size_t serverTransfers = 0;
    std::uint64_t bytesServed = 0;
};
class DataProducerRpc final : public v6::DataProducerService
{
public:
    DataProducerRpc(
        ProducerDataStore& store, std::string producerInstanceId, std::size_t maxTransfers = kConcurrentTransfers
    );
    void
    Describe(google::protobuf::RpcController*, const v6::DataObjectRequest*, v6::DataDescribeResponse*, google::protobuf::Closure*)
        override;
    void
    Acquire(google::protobuf::RpcController*, const v6::DataAcquireRequest*, v6::DataAcquireResponse*, google::protobuf::Closure*)
        override;
    void
    Read(google::protobuf::RpcController*, const v6::DataChunkRequest*, v6::DataChunkResponse*, google::protobuf::Closure*)
        override;
    void
    ReleaseLease(google::protobuf::RpcController*, const v6::DataReleaseRequest*, v6::DataReleaseResponse*, google::protobuf::Closure*)
        override;
    void
    ConsumePublication(google::protobuf::RpcController*, const v6::DataConsumeRequest*, v6::DataConsumeResponse*, google::protobuf::Closure*)
        override;
    /** @brief 独立采样本 RPC 的在途传输和累计字节，不聚合其他对象。 */
    DataProducerRpcSnapshot Snapshot() const;

private:
    std::optional<DataReference> Object(const v6::DataObjectRequest& request) const;
    ProducerDataStore& m_store;
    std::string m_producerInstanceId;
    std::size_t m_maxTransfers;
    mutable std::mutex m_mutex;
    std::size_t m_activeTransfers = 0;
    std::uint64_t m_bytesServed = 0;
};
}  // namespace dcp::data
#endif

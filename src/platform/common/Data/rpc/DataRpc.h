/** @brief 数据RPC适配；业务与登记实现不进入通用数据模块。 */
#ifndef DCP_COMMON_DATA_RPC_DATA_RPC_H
#define DCP_COMMON_DATA_RPC_DATA_RPC_H

#include <functional>
#include <mutex>
#include <optional>
#include <string>

#include "common/Data/runtime/ProducerDataStore.h"
#include "data_v4.pb.h"

namespace dcp::data {
using DataResolverPort = std::function<std::optional<std::string>(const DataReference&)>;
class DataResolverRpc final : public v4::DataResolverService
{
public:
    DataResolverRpc(std::string instanceId, DataResolverPort resolve);
    void
    Resolve(google::protobuf::RpcController*, const v4::DataResolveRequest*, v4::DataResolveResponse*, google::protobuf::Closure*)
        override;

private:
    std::string m_instanceId;
    DataResolverPort m_resolve;
};
class DataProducerRpc final : public v4::DataProducerService
{
public:
    DataProducerRpc(
        ProducerDataStore& store, std::string producerInstanceId, std::size_t maxTransfers = kConcurrentTransfers
    );
    void
    Describe(google::protobuf::RpcController*, const v4::DataObjectRequest*, v4::DataDescribeResponse*, google::protobuf::Closure*)
        override;
    void
    Acquire(google::protobuf::RpcController*, const v4::DataAcquireRequest*, v4::DataAcquireResponse*, google::protobuf::Closure*)
        override;
    void
    Read(google::protobuf::RpcController*, const v4::DataChunkRequest*, v4::DataChunkResponse*, google::protobuf::Closure*)
        override;
    void
    Release(google::protobuf::RpcController*, const v4::DataReleaseRequest*, v4::DataReleaseResponse*, google::protobuf::Closure*)
        override;
    DataStatistics Snapshot() const;

private:
    std::optional<DataReference> Object(const v4::DataObjectRequest& request) const;
    ProducerDataStore& m_store;
    std::string m_producerInstanceId;
    std::size_t m_maxTransfers;
    mutable std::mutex m_mutex;
    std::size_t m_activeTransfers = 0;
    std::uint64_t m_bytesServed = 0;
};
}  // namespace dcp::data
#endif

/** @brief Platform 的生产者登记解析 RPC；只消费已验证目录端口。 */
#ifndef DCP_PLATFORM_NODE_DATA_RESOLVER_RPC_H
#define DCP_PLATFORM_NODE_DATA_RESOLVER_RPC_H

#include <functional>
#include <optional>
#include <string>

#include "contracts/PayloadContract.h"
#include "data_v7.pb.h"

namespace dcp::data {
using DataResolverPort = std::function<std::optional<std::string>(const DataReference&)>;
class DataResolverRpc final : public v7::DataResolverService
{
public:
    /** @brief 本实例生产者由显式 localEndpoint 解析，其余身份只查询已验证登记端口。 */
    DataResolverRpc(std::string instanceId, DataResolverPort resolve, std::string localEndpoint = {});
    void
    Resolve(google::protobuf::RpcController*, const v7::DataResolveRequest*, v7::DataResolveResponse*, google::protobuf::Closure*)
        override;

private:
    std::string m_instanceId;
    DataResolverPort m_resolve;
    std::string m_localEndpoint;
};
}  // namespace dcp::data
#endif  // DCP_PLATFORM_NODE_DATA_RESOLVER_RPC_H

#include "DataResolverRpc.h"

#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>

#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"
#include "transport/ExecutionV6Codec.h"

namespace dcp::data {
DataResolverRpc::DataResolverRpc(std::string instanceId, DataResolverPort resolve, std::string localEndpoint)
    : m_instanceId(std::move(instanceId))
    , m_resolve(std::move(resolve))
    , m_localEndpoint(std::move(localEndpoint))
{
    if (!IsValidUuid(m_instanceId) || !m_resolve) {
        throw std::invalid_argument("数据登记解析端口或实例非法");
    }
    if (!m_localEndpoint.empty()) {
        net::RequireFixed("本实例数据端点", m_localEndpoint);
    }
}
void DataResolverRpc::Resolve(
    google::protobuf::RpcController*, const v6::DataResolveRequest* request, v6::DataResolveResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(6);
    try {
        const auto reference = request ? protocol::v6::ReadDataReference(request->reference()) : std::nullopt;
        if (!reference || request->protocol_version() != 6) {
            response->mutable_error()->set_code(v6::DataError::INVALID_ARGUMENT);
            response->mutable_error()->set_message("数据解析引用或协议版本非法");
            return;
        }
        if (request->expected_instance_id() != m_instanceId) {
            response->mutable_error()->set_code(v6::DataError::INSTANCE_MISMATCH);
            response->mutable_error()->set_message("数据解析目的实例已更换");
            return;
        }
        std::optional<std::string> endpoint;
        if (!m_localEndpoint.empty() && reference->nodeInstanceId == m_instanceId &&
            reference->producerInstanceId == m_instanceId) {
            endpoint = m_localEndpoint;
        } else {
            endpoint = m_resolve(*reference);
        }
        if (!endpoint) {
            response->mutable_error()->set_code(v6::DataError::NOT_FOUND);
            response->mutable_error()->set_message("生产者没有当前已验证登记");
            return;
        }
        net::RequireFixed("数据生产者端点", *endpoint);
        response->set_resolved(true);
        response->set_endpoint(*endpoint);
    } catch (const std::exception& error) {
        response->mutable_error()->set_code(v6::DataError::TRANSPORT_FAILURE);
        response->mutable_error()->set_message("数据解析失败：" + std::string(error.what()));
    } catch (...) {
        response->mutable_error()->set_code(v6::DataError::TRANSPORT_FAILURE);
        response->mutable_error()->set_message("数据解析发生未知异常");
    }
}
}  // namespace dcp::data

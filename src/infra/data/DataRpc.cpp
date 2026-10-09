#include "DataRpc.h"

#include <limits>
#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>

#include "DataClient.h"
#include "DataOptions.h"
#include "DataStatistics.h"
#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"
#include "infra/protocol/ExecutionV4Codec.h"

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
    google::protobuf::RpcController*, const v4::DataResolveRequest* request, v4::DataResolveResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    try {
        const auto reference = request ? protocol::v4::ReadDataReference(request->reference()) : std::nullopt;
        if (!reference || request->protocol_version() != 4 || request->expected_instance_id() != m_instanceId) {
            response->set_message("数据解析身份或目的实例非法");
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
            response->set_message("生产者没有当前已验证登记");
            return;
        }
        net::RequireFixed("数据生产者端点", *endpoint);
        response->set_resolved(true);
        response->set_endpoint(*endpoint);
    } catch (const std::exception& error) {
        response->set_message("数据解析失败：" + std::string(error.what()));
    } catch (...) {
        response->set_message("数据解析发生未知异常");
    }
}
DataProducerRpc::DataProducerRpc(ProducerDataStore& store, std::string producerInstanceId, std::size_t maxTransfers)
    : m_store(store)
    , m_producerInstanceId(std::move(producerInstanceId))
    , m_maxTransfers(maxTransfers)
{
    if (!IsValidUuid(m_producerInstanceId) || maxTransfers == 0) {
        throw std::invalid_argument("数据生产者实例或传输上限非法");
    }
}
std::optional<DataReference> DataProducerRpc::Object(const v4::DataObjectRequest& request) const
{
    auto reference = protocol::v4::ReadDataReference(request.reference());
    if (!reference || request.protocol_version() != 4 || request.expected_instance_id() != m_producerInstanceId ||
        reference->producerInstanceId != m_producerInstanceId) {
        return std::nullopt;
    }
    return reference;
}
void DataProducerRpc::Describe(
    google::protobuf::RpcController*, const v4::DataObjectRequest* request, v4::DataDescribeResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    const auto reference = request ? Object(*request) : std::nullopt;
    const auto described = reference ? m_store.Describe(*reference) : std::nullopt;
    if (!described) {
        response->set_message("数据对象未Ready或身份/内容不匹配");
        return;
    }
    response->set_ready(true);
    protocol::v4::WriteDataReference(*described, response->mutable_reference());
}
void DataProducerRpc::Acquire(
    google::protobuf::RpcController*, const v4::DataAcquireRequest* request, v4::DataAcquireResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    const auto arrival = DataTimePoint::clock::now();
    response->set_protocol_version(4);
    try {
        const auto reference = request ? Object(request->object()) : std::nullopt;
        if (!reference || request->remaining_timeout_ms() == 0 ||
            request->remaining_timeout_ms() > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
            response->set_message("数据获取身份或期限非法");
            return;
        }
        auto acquired =
            m_store.Acquire(*reference, arrival + std::chrono::milliseconds(request->remaining_timeout_ms()));
        if (auto* failure = std::get_if<BlobFailure>(&acquired)) {
            response->set_message(failure->message);
            return;
        }
        response->set_acquired(true);
        response->set_lease_id(std::get<std::string>(std::move(acquired)));
    } catch (const std::exception& error) {
        response->set_message("获取数据失败：" + std::string(error.what()));
    } catch (...) {
        response->set_message("获取数据发生未知异常");
    }
}
void DataProducerRpc::Read(
    google::protobuf::RpcController*, const v4::DataChunkRequest* request, v4::DataChunkResponse* response,
    google::protobuf::Closure* done
)
{
    struct TransferPermit
    {
        DataProducerRpc& owner;
        bool acquired = false;
        ~TransferPermit()
        {
            if (acquired) {
                std::lock_guard<std::mutex> lock(owner.m_mutex);
                --owner.m_activeTransfers;
            }
        }
    };
    // 声明顺序保证done返回后才释放分块借用和传输额度，包括同步重入。
    TransferPermit permit{*this};
    std::shared_ptr<DataObjectLease> lease;
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    const auto reference = request ? Object(request->object()) : std::nullopt;
    if (!reference || !IsValidUuid(request->lease_id()) || request->length() == 0 || request->length() > kChunkBytes ||
        request->offset() > reference->length || request->length() > reference->length - request->offset()) {
        response->set_message("数据分块参数非法或超过1MiB");
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_activeTransfers >= m_maxTransfers) {
            response->set_message("数据并发传输容量已满");
            return;
        }
        ++m_activeTransfers;
    }
    permit.acquired = true;
    try {
        lease = m_store.Borrow(*reference, request->lease_id());
        if (!lease) {
            response->set_message("数据获取租约不存在或已过期");
            return;
        }
        auto& bytes = *response->mutable_data();
        bytes.resize(request->length());
        std::size_t read = 0;
        std::string error;
        if (!lease->Read(static_cast<std::size_t>(request->offset()), bytes.data(), bytes.size(), read, error) ||
            read != bytes.size()) {
            response->clear_data();
            response->set_message("数据分块读取失败：" + error);
            return;
        }
        response->set_succeeded(true);
        std::lock_guard<std::mutex> lock(m_mutex);
        m_bytesServed += read;
    } catch (const std::exception& error) {
        response->clear_data();
        response->set_message("数据读取异常：" + std::string(error.what()));
    } catch (...) {
        response->clear_data();
        response->set_message("数据读取发生未知异常");
    }
}
void DataProducerRpc::Release(
    google::protobuf::RpcController*, const v4::DataReleaseRequest* request, v4::DataReleaseResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    const auto reference = request ? Object(request->object()) : std::nullopt;
    if (!reference) {
        return;
    }
    bool released = false;
    if (!request->lease_id().empty()) {
        released = m_store.Release(*reference, request->lease_id());
    }
    if (request->release_source()) {
        released = m_store.ReleaseSource(*reference) || released;
    }
    response->set_released(released);
}
DataStatistics DataProducerRpc::Snapshot() const
{
    DataStatistics snapshot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        snapshot.serverTransfers = m_activeTransfers;
        snapshot.bytesServed = m_bytesServed;
    }
    const auto stored = m_store.Snapshot();
    snapshot.storedBytes = stored.storage.usedBytes;
    snapshot.objects = stored.objects;
    snapshot.leases = stored.leases;
    return snapshot;
}
DataStatistics DataProducerRpc::Snapshot(const DataClient& client) const
{
    auto snapshot = Snapshot();
    const auto transfers = client.Snapshot();
    snapshot.clientTransfers = transfers.activeTransfers;
    snapshot.bytesRead = transfers.bytesRead;
    return snapshot;
}
}  // namespace dcp::data

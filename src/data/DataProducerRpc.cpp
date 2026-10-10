#include "DataProducerRpc.h"

#include <chrono>
#include <limits>
#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>

#include "DataOptions.h"
#include "DataRpcCodec.h"
#include "infra/identity/Uuid.h"
#include "transport/ExecutionV7Codec.h"

namespace dcp::data {
namespace {
template <typename RpcResponse>
void SetFailure(RpcResponse* response, DataCode code, std::string message)
{
    WriteFailure({code, std::move(message)}, response->mutable_error());
}
}  // namespace

DataProducerRpc::DataProducerRpc(ProducerDataStore& store, std::string producerInstanceId, std::size_t maxTransfers)
    : m_store(store)
    , m_producerInstanceId(std::move(producerInstanceId))
    , m_maxTransfers(maxTransfers)
{
    if (!IsValidUuid(m_producerInstanceId) || maxTransfers == 0) {
        throw std::invalid_argument("数据生产者实例或传输上限非法");
    }
}
std::optional<DataReference> DataProducerRpc::Object(const v7::DataObjectRequest& request) const
{
    auto reference = protocol::v7::ReadDataReference(request.reference());
    if (!reference || request.protocol_version() != 7 || request.expected_instance_id() != m_producerInstanceId ||
        reference->producerInstanceId != m_producerInstanceId) {
        return std::nullopt;
    }
    return reference;
}
void DataProducerRpc::Describe(
    google::protobuf::RpcController*, const v7::DataObjectRequest* request, v7::DataDescribeResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(7);
    const auto reference = request ? Object(*request) : std::nullopt;
    const auto described = reference ? m_store.Describe(*reference) : std::nullopt;
    if (!described) {
        SetFailure(response, DataCode::kNotFound, "数据对象未Ready或身份/内容不匹配");
        return;
    }
    response->set_ready(true);
    protocol::v7::WriteDataReference(*described, response->mutable_reference());
}
void DataProducerRpc::Acquire(
    google::protobuf::RpcController*, const v7::DataAcquireRequest* request, v7::DataAcquireResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    const auto arrival = std::chrono::steady_clock::now();
    response->set_protocol_version(7);
    try {
        const auto reference = request ? Object(request->object()) : std::nullopt;
        if (!reference || request->remaining_timeout_ms() == 0 ||
            request->remaining_timeout_ms() > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
            SetFailure(response, DataCode::kInvalidArgument, "数据获取身份或期限非法");
            return;
        }
        auto acquired =
            m_store.Acquire(*reference, arrival + std::chrono::milliseconds(request->remaining_timeout_ms()));
        if (auto* failure = std::get_if<DataFailure>(&acquired)) {
            WriteFailure(*failure, response->mutable_error());
            return;
        }
        response->set_acquired(true);
        response->set_lease_id(std::get<std::string>(std::move(acquired)));
    } catch (const std::exception& error) {
        SetFailure(response, DataCode::kStorageFailure, "获取数据失败：" + std::string(error.what()));
    } catch (...) {
        SetFailure(response, DataCode::kStorageFailure, "获取数据发生未知异常");
    }
}
void DataProducerRpc::Read(
    google::protobuf::RpcController*, const v7::DataChunkRequest* request, v7::DataChunkResponse* response,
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
    response->set_protocol_version(7);
    const auto reference = request ? Object(request->object()) : std::nullopt;
    if (!reference || !IsValidUuid(request->lease_id()) || request->length() == 0 || request->length() > kChunkBytes ||
        request->offset() > reference->length || request->length() > reference->length - request->offset()) {
        SetFailure(response, DataCode::kInvalidArgument, "数据分块参数非法或超过1MiB");
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_activeTransfers >= m_maxTransfers) {
            SetFailure(response, DataCode::kCapacity, "数据并发传输容量已满");
            return;
        }
        ++m_activeTransfers;
    }
    permit.acquired = true;
    try {
        lease = m_store.Borrow(*reference, request->lease_id());
        if (!lease) {
            SetFailure(response, DataCode::kNotFound, "数据获取租约不存在或已过期");
            return;
        }
        auto& bytes = *response->mutable_data();
        bytes.resize(request->length());
        std::size_t read = 0;
        std::string error;
        if (!lease->Read(static_cast<std::size_t>(request->offset()), bytes.data(), bytes.size(), read, error) ||
            read != bytes.size()) {
            response->clear_data();
            SetFailure(response, DataCode::kStorageFailure, "数据分块读取失败：" + error);
            return;
        }
        response->set_succeeded(true);
        std::lock_guard<std::mutex> lock(m_mutex);
        m_bytesServed += read;
    } catch (const std::exception& error) {
        response->clear_data();
        SetFailure(response, DataCode::kStorageFailure, "数据读取异常：" + std::string(error.what()));
    } catch (...) {
        response->clear_data();
        SetFailure(response, DataCode::kStorageFailure, "数据读取发生未知异常");
    }
}
void DataProducerRpc::ReleaseLease(
    google::protobuf::RpcController*, const v7::DataReleaseRequest* request, v7::DataReleaseResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(7);
    try {
        const auto reference = request ? Object(request->object()) : std::nullopt;
        if (!reference || !IsValidUuid(request->lease_id())) {
            SetFailure(response, DataCode::kInvalidArgument, "读取租约释放身份非法");
            return;
        }
        response->set_released(m_store.Release(*reference, request->lease_id()));
    } catch (...) {
        SetFailure(response, DataCode::kStorageFailure, "读取租约释放异常");
    }
}
void DataProducerRpc::ConsumePublication(
    google::protobuf::RpcController*, const v7::DataConsumeRequest* request, v7::DataConsumeResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(7);
    try {
        const auto reference = request ? Object(request->object()) : std::nullopt;
        if (!reference) {
            SetFailure(response, DataCode::kUnauthorized, "消费确认对象或生产者身份非法");
            return;
        }
        auto consumed = m_store.Consume({*reference, request->consumption_token()});
        if (const auto* failure = std::get_if<DataFailure>(&consumed)) {
            WriteFailure(*failure, response->mutable_error());
            return;
        }
        if (std::get<DataConsumeResult>(consumed) == DataConsumeResult::kConsumed) {
            response->set_disposition(v7::DataConsumeResponse::CONSUMED);
        } else {
            response->set_disposition(v7::DataConsumeResponse::ALREADY_ABSENT);
        }
    } catch (...) {
        SetFailure(response, DataCode::kStorageFailure, "数据消费确认异常");
    }
}
DataProducerRpcSnapshot DataProducerRpc::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return {m_activeTransfers, m_bytesServed};
}
}  // namespace dcp::data


#include "DataClient.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "DataRpcCodec.h"
#include "data_v7.pb.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "infra/net/Endpoint.h"
#include "transport/ExecutionV7Codec.h"

namespace dcp::data {
namespace {
int Timeout(std::chrono::steady_clock::time_point deadline)
{
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    return static_cast<int>(std::clamp<std::int64_t>(remaining.count(), 0, 1000));
}
std::shared_ptr<brpc::Channel> Channel(const std::string& endpoint)
{
    net::RequireFixed("数据端点", endpoint);
    auto channel = std::make_shared<brpc::Channel>();
    brpc::ChannelOptions options;
    options.timeout_ms = 1000;
    options.connect_timeout_ms = 200;
    options.max_retry = 0;
    options.backup_request_ms = -1;
    if (channel->Init(endpoint.c_str(), &options) != 0) {
        throw std::runtime_error("无法初始化数据通道");
    }
    return channel;
}
void WriteObject(const DataReference& reference, v7::DataObjectRequest* request)
{
    request->set_protocol_version(7);
    request->set_expected_instance_id(reference.producerInstanceId);
    protocol::v7::WriteDataReference(reference, request->mutable_reference());
}
}  // namespace
struct DataClient::State
{
    std::string resolverEndpoint;
    std::size_t maxTransfers;
    mutable std::mutex mutex;
    std::condition_variable condition;
    DataClientSnapshot snapshot;
};
struct DataClient::ReadSession
{
    // 客户端计数最后归还；覆盖Channel、分块响应及Release尾部。
    struct Permit
    {
        std::shared_ptr<DataClient::State> state;
        ~Permit()
        {
            if (state) {
                std::lock_guard<std::mutex> lock(state->mutex);
                --state->snapshot.activeTransfers;
                state->condition.notify_all();
            }
        }
    } permit;
    std::shared_ptr<brpc::Channel> channel;
    DataReference reference;
    std::string leaseId;
    std::chrono::steady_clock::time_point deadline;
    std::function<bool()> stopRequested;
    ~ReadSession()
    {
        if (!channel || leaseId.empty()) {
            return;
        }
        try {
            v7::DataReleaseRequest request;
            WriteObject(reference, request.mutable_object());
            request.set_lease_id(leaseId);
            v7::DataReleaseResponse response;
            brpc::Controller controller;
            controller.set_timeout_ms(200);
            controller.set_max_retry(0);
            v7::DataProducerService_Stub stub(channel.get());
            stub.ReleaseLease(&controller, &request, &response, nullptr);
        } catch (...) {
            WARNLOG("数据释放RPC异常，来源租约保留到生产者期限清理");
        }
    }
    std::optional<DataFailure> Read(std::size_t offset, char* buffer, std::size_t length, std::size_t& read) const;
    std::optional<DataFailure> Consume(DataConsumption consumption) const;
    std::optional<DataFailure> StopFailure() const
    {
        {
            std::lock_guard<std::mutex> lock(permit.state->mutex);
            if (permit.state->snapshot.closed) {
                return DataFailure{DataCode::kClosed, "数据客户端已关闭"};
            }
        }
        if (stopRequested && stopRequested()) {
            return DataFailure{DataCode::kCancelled, "数据传输已取消"};
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return DataFailure{DataCode::kTimeout, "数据传输期限已到"};
        }
        return std::nullopt;
    }
};
std::optional<DataFailure> DataClient::ReadSession::Read(
    std::size_t offset, char* buffer, std::size_t length, std::size_t& read
) const
{
    try {
        if (auto failure = StopFailure()) {
            return failure;
        }
        v7::DataChunkRequest request;
        WriteObject(reference, request.mutable_object());
        request.set_lease_id(leaseId);
        request.set_offset(offset);
        request.set_length(static_cast<std::uint32_t>(length));
        v7::DataChunkResponse response;
        brpc::Controller controller;
        const auto timeout = Timeout(deadline);
        if (timeout == 0) {
            return DataFailure{DataCode::kTimeout, "数据分块发起前剩余期限不足"};
        }
        controller.set_timeout_ms(timeout);
        controller.set_max_retry(0);
        v7::DataProducerService_Stub stub(channel.get());
        stub.Read(&controller, &request, &response, nullptr);
        if (auto failure = StopFailure()) {
            return failure;
        }
        if (controller.Failed()) {
            return DataFailure{DataCode::kTransportFailure, "数据生产者读取 RPC 失败：" + controller.ErrorText()};
        }
        if (response.protocol_version() != 7) {
            return DataFailure{DataCode::kTransportFailure, "数据分块响应协议版本失配"};
        }
        if (response.has_error()) {
            return ReadFailure(response.error());
        }
        if (!response.succeeded() || response.data().size() != length) {
            return DataFailure{DataCode::kIntegrityFailure, "数据分块长度失配"};
        }
        std::memcpy(buffer, response.data().data(), length);
        read = length;
        std::lock_guard<std::mutex> lock(permit.state->mutex);
        permit.state->snapshot.bytesRead += length;
        return std::nullopt;
    } catch (const std::exception& exception) {
        return DataFailure{DataCode::kTransportFailure, "数据读取异常：" + std::string(exception.what())};
    } catch (...) {
        return DataFailure{DataCode::kTransportFailure, "数据读取发生未知异常"};
    }
}
std::optional<DataFailure> DataClient::ReadSession::Consume(DataConsumption consumption) const
{
    // 同一 ReadSession 的许可覆盖确认 RPC 及其返回尾部；清理不重试、不重放执行。
    v7::DataConsumeRequest request;
    WriteObject(consumption.reference, request.mutable_object());
    request.set_consumption_token(std::move(consumption.token));
    v7::DataConsumeResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(200);
    controller.set_max_retry(0);
    v7::DataProducerService_Stub stub(channel.get());
    stub.ConsumePublication(&controller, &request, &response, nullptr);
    std::optional<DataFailure> failure;
    if (controller.Failed()) {
        failure = DataFailure{DataCode::kTransportFailure, "数据消费确认 RPC 失败"};
    } else if (response.protocol_version() != 7) {
        failure = DataFailure{DataCode::kTransportFailure, "数据消费确认协议版本失配"};
    } else if (response.has_error()) {
        failure = ReadFailure(response.error());
    } else if (response.disposition() != v7::DataConsumeResponse::CONSUMED &&
               response.disposition() != v7::DataConsumeResponse::ALREADY_ABSENT) {
        failure = DataFailure{DataCode::kTransportFailure, "数据消费确认结果未知"};
    }
    if (failure) {
        std::lock_guard<std::mutex> lock(permit.state->mutex);
        ++permit.state->snapshot.consumptionFailures;
    }
    return failure;
}
DataClient::DataClient(std::string resolverEndpoint, std::size_t maxTransfers)
    : m_state(std::make_shared<State>())
{
    net::RequireFixed("数据登记端点", resolverEndpoint);
    if (maxTransfers == 0) {
        throw std::invalid_argument("数据传输上限必须为正数");
    }
    m_state->resolverEndpoint = std::move(resolverEndpoint);
    m_state->maxTransfers = maxTransfers;
}
DataClient::~DataClient()
{
    Close();
}
std::variant<std::string, DataFailure> DataClient::ResolveProducer(
    const std::string& resolverEndpoint, const std::string& resolverInstanceId, const DataReference& reference,
    std::chrono::steady_clock::time_point deadline
)
{
    if (ValidateReference(reference) || !IsValidUuid(resolverInstanceId) || Timeout(deadline) == 0) {
        return DataFailure{DataCode::kInvalidArgument, "数据引用、登记代次或剩余期限非法"};
    }
    auto channel = Channel(resolverEndpoint);
    v7::DataResolveRequest request;
    request.set_protocol_version(7);
    request.set_expected_instance_id(resolverInstanceId);
    protocol::v7::WriteDataReference(reference, request.mutable_reference());
    v7::DataResolveResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(Timeout(deadline));
    controller.set_max_retry(0);
    v7::DataResolverService_Stub stub(channel.get());
    stub.Resolve(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return DataFailure{DataCode::kTransportFailure, "数据登记解析 RPC 失败：" + controller.ErrorText()};
    }
    if (response.protocol_version() != 7) {
        return DataFailure{DataCode::kInstanceMismatch, "数据登记解析协议版本失配"};
    }
    if (response.has_error()) {
        return ReadFailure(response.error());
    }
    if (!response.resolved()) {
        return DataFailure{DataCode::kNotFound, response.message()};
    }
    net::RequireFixed("已登记生产者", response.endpoint());
    return response.endpoint();
}
DataReadResult DataClient::Acquire(
    const DataReference& reference, const std::string& resolverInstanceId,
    std::chrono::steady_clock::time_point deadline, std::function<bool()> stopRequested
)
{
    if (ValidateReference(reference) || !IsValidUuid(resolverInstanceId)) {
        return DataFailure{DataCode::kInvalidArgument, "数据引用或登记身份非法"};
    }
    auto session = std::make_shared<ReadSession>();
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        if (m_state->snapshot.closed) {
            return DataFailure{DataCode::kClosed, "数据客户端已关闭"};
        }
        if (m_state->snapshot.activeTransfers >= m_state->maxTransfers) {
            return DataFailure{DataCode::kCapacity, "数据客户端并发读取租约容量已满"};
        }
        ++m_state->snapshot.activeTransfers;
        session->permit.state = m_state;
    }
    session->reference = reference;
    session->deadline = deadline;
    session->stopRequested = std::move(stopRequested);
    try {
        if (auto failure = session->StopFailure()) {
            return std::move(*failure);
        }
        auto resolved = ResolveProducer(m_state->resolverEndpoint, resolverInstanceId, reference, deadline);
        if (auto* failure = std::get_if<DataFailure>(&resolved)) {
            return std::move(*failure);
        }
        session->channel = Channel(std::get<std::string>(resolved));
        v7::DataAcquireRequest request;
        WriteObject(reference, request.mutable_object());
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (auto failure = session->StopFailure()) {
            return std::move(*failure);
        }
        if (remaining.count() <= 0) {
            return DataFailure{DataCode::kTimeout, "数据登记解析后剩余期限不足"};
        }
        request.set_remaining_timeout_ms(static_cast<std::uint64_t>(remaining.count()));
        v7::DataAcquireResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(Timeout(deadline));
        controller.set_max_retry(0);
        v7::DataProducerService_Stub stub(session->channel.get());
        stub.Acquire(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            return DataFailure{DataCode::kTransportFailure, "数据获取 RPC 失败：" + controller.ErrorText()};
        }
        if (response.protocol_version() != 7) {
            return DataFailure{DataCode::kInstanceMismatch, "数据获取协议版本失配"};
        }
        if (response.has_error()) {
            return ReadFailure(response.error());
        }
        if (!response.acquired() || !IsValidUuid(response.lease_id())) {
            return DataFailure{DataCode::kIntegrityFailure, "数据获取响应缺少有效租约"};
        }
        session->leaseId = response.lease_id();
        if (auto failure = session->StopFailure()) {
            return std::move(*failure);
        }
        return DataReadLease(
            reference,
            [session](std::size_t offset, char* buffer, std::size_t length, std::size_t& read) {
                return session->Read(offset, buffer, length, read);
            },
            [session](DataConsumption consumption) { return session->Consume(std::move(consumption)); }
        );
    } catch (const std::exception& error) {
        return DataFailure{DataCode::kTransportFailure, "数据获取异常：" + std::string(error.what())};
    } catch (...) {
        return DataFailure{DataCode::kTransportFailure, "数据获取发生未知异常"};
    }
}
std::variant<execution_contract::ExecutionPayload, DataFailure> DataClient::Materialize(
    execution_contract::ExecutionPayload payload, const std::string& resolverInstanceId,
    std::chrono::steady_clock::time_point deadline, std::function<bool()> stopRequested
)
{
    const auto* reference = payload.Reference();
    if (!reference) {
        return payload;
    }
    auto acquired = Acquire(*reference, resolverInstanceId, deadline, std::move(stopRequested));
    if (auto* failure = std::get_if<DataFailure>(&acquired)) {
        return std::move(*failure);
    }
    auto lease = std::get<DataReadLease>(std::move(acquired));
    auto owned = lease.ReadAll();
    if (auto* failure = std::get_if<DataFailure>(&owned)) {
        return std::move(*failure);
    }
    auto consumption = payload.TakeConsumption();
    payload.Materialize(std::get<std::string>(std::move(owned)));
    if (consumption) {
        if (lease.ConfirmConsumption(std::move(*consumption))) {
            WARNLOG("拥有数据后的消费确认失败，由发布期限回收兜底");
        }
    }
    return payload;
}
void DataClient::Close()
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->snapshot.closed = true;
}
bool DataClient::WaitDrained(std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(m_state->mutex);
    return m_state->condition.wait_for(lock, timeout, [this] { return m_state->snapshot.activeTransfers == 0; });
}
DataClientSnapshot DataClient::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    return m_state->snapshot;
}
}  // namespace dcp::data

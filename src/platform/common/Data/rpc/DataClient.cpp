#include "DataClient.h"

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "Net/Endpoint.h"
#include "common/Data/runtime/DataDigest.h"
#include "common/Protocol/ExecutionV4Codec.h"
#include "data_v4.pb.h"

namespace dcp::data {
namespace {
int Timeout(DataTimePoint deadline)
{
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - DataTimePoint::clock::now());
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
void WriteObject(const DataReference& reference, v4::DataObjectRequest* request)
{
    request->set_protocol_version(4);
    request->set_expected_instance_id(reference.producerInstanceId);
    protocol::v4::WriteDataReference(reference, request->mutable_reference());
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
struct DataReadLease::Impl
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
    DataTimePoint deadline;
    std::function<bool()> stopRequested;
    ~Impl()
    {
        if (!channel || leaseId.empty()) {
            return;
        }
        try {
            v4::DataReleaseRequest request;
            WriteObject(reference, request.mutable_object());
            request.set_lease_id(leaseId);
            request.set_release_source(true);
            v4::DataReleaseResponse response;
            brpc::Controller controller;
            controller.set_timeout_ms(200);
            controller.set_max_retry(0);
            v4::DataProducerService_Stub stub(channel.get());
            stub.Release(&controller, &request, &response, nullptr);
        } catch (...) {
            WARNLOG("数据释放RPC异常，来源租约保留到生产者期限清理");
        }
    }
    bool Stopped() const
    {
        {
            std::lock_guard<std::mutex> lock(permit.state->mutex);
            if (permit.state->snapshot.closed) {
                return true;
            }
        }
        return (stopRequested && stopRequested()) || DataTimePoint::clock::now() >= deadline;
    }
};
DataReadLease::DataReadLease(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}
DataReadLease::DataReadLease(DataReadLease&&) noexcept = default;
DataReadLease& DataReadLease::operator=(DataReadLease&&) noexcept = default;
DataReadLease::~DataReadLease() = default;
const DataReference& DataReadLease::Reference() const
{
    return m_impl->reference;
}
bool DataReadLease::Read(std::size_t offset, char* buffer, std::size_t length, std::size_t& read, std::string& error)
    const
{
    read = 0;
    if (!m_impl || length > kChunkBytes || (length != 0 && !buffer) || offset > m_impl->reference.length ||
        length > m_impl->reference.length - offset) {
        error = "数据读取参数非法";
        return false;
    }
    if (length == 0) {
        return true;
    }
    try {
        if (m_impl->Stopped()) {
            error = "数据传输已取消或期限已到";
            return false;
        }
        v4::DataChunkRequest request;
        WriteObject(m_impl->reference, request.mutable_object());
        request.set_lease_id(m_impl->leaseId);
        request.set_offset(offset);
        request.set_length(static_cast<std::uint32_t>(length));
        v4::DataChunkResponse response;
        brpc::Controller controller;
        const auto timeout = Timeout(m_impl->deadline);
        if (timeout == 0) {
            error = "数据分块发起前剩余期限不足";
            return false;
        }
        controller.set_timeout_ms(timeout);
        controller.set_max_retry(0);
        v4::DataProducerService_Stub stub(m_impl->channel.get());
        stub.Read(&controller, &request, &response, nullptr);
        if (controller.Failed() || response.protocol_version() != 4 || !response.succeeded() ||
            response.data().size() != length || m_impl->Stopped()) {
            error = controller.Failed() ? "数据生产者读取RPC失败：" + controller.ErrorText()
                                        : "数据分块失败、长度失配或取消：" + response.message();
            return false;
        }
        std::memcpy(buffer, response.data().data(), length);
        read = length;
        std::lock_guard<std::mutex> lock(m_impl->permit.state->mutex);
        m_impl->permit.state->snapshot.bytesRead += length;
        return true;
    } catch (const std::exception& exception) {
        error = "数据读取异常：" + std::string(exception.what());
        return false;
    } catch (...) {
        error = "数据读取发生未知异常";
        return false;
    }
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
std::optional<std::string> DataClient::ResolveProducer(
    const std::string& resolverEndpoint, const std::string& resolverInstanceId, const DataReference& reference,
    DataTimePoint deadline, std::string& error
)
{
    if (ValidateReference(reference) || !IsValidUuid(resolverInstanceId) || Timeout(deadline) == 0) {
        error = "数据引用、登记代次或剩余期限非法";
        return std::nullopt;
    }
    auto channel = Channel(resolverEndpoint);
    v4::DataResolveRequest request;
    request.set_protocol_version(4);
    request.set_expected_instance_id(resolverInstanceId);
    protocol::v4::WriteDataReference(reference, request.mutable_reference());
    v4::DataResolveResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(Timeout(deadline));
    controller.set_max_retry(0);
    v4::DataResolverService_Stub stub(channel.get());
    stub.Resolve(&controller, &request, &response, nullptr);
    if (controller.Failed() || response.protocol_version() != 4 || !response.resolved()) {
        error = controller.Failed() ? "数据登记解析RPC失败：" + controller.ErrorText() : response.message();
        return std::nullopt;
    }
    net::RequireFixed("已登记生产者", response.endpoint());
    return response.endpoint();
}
DataReadResult DataClient::Acquire(
    const DataReference& reference, const std::string& resolverInstanceId, DataTimePoint deadline,
    std::function<bool()> stopRequested
)
{
    auto lease = std::make_unique<DataReadLease::Impl>();
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        if (m_state->snapshot.closed || m_state->snapshot.activeTransfers >= m_state->maxTransfers) {
            return DataFailure{"数据客户端已关闭或并发传输容量已满"};
        }
        ++m_state->snapshot.activeTransfers;
        lease->permit.state = m_state;
    }
    lease->reference = reference;
    lease->deadline = deadline;
    lease->stopRequested = std::move(stopRequested);
    try {
        if (lease->Stopped()) {
            return DataFailure{"获取数据前已经取消或期限已到"};
        }
        std::string error;
        const auto endpoint =
            ResolveProducer(m_state->resolverEndpoint, resolverInstanceId, reference, deadline, error);
        if (!endpoint) {
            return DataFailure{std::move(error)};
        }
        lease->channel = Channel(*endpoint);
        v4::DataAcquireRequest request;
        WriteObject(reference, request.mutable_object());
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - DataTimePoint::clock::now());
        if (remaining.count() <= 0 || lease->Stopped()) {
            return DataFailure{"数据登记解析后期限已到或已取消"};
        }
        request.set_remaining_timeout_ms(static_cast<std::uint64_t>(remaining.count()));
        v4::DataAcquireResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(Timeout(deadline));
        controller.set_max_retry(0);
        v4::DataProducerService_Stub stub(lease->channel.get());
        stub.Acquire(&controller, &request, &response, nullptr);
        if (controller.Failed() || response.protocol_version() != 4 || !response.acquired() ||
            !IsValidUuid(response.lease_id())) {
            return DataFailure{controller.Failed() ? "数据获取RPC失败：" + controller.ErrorText() : response.message()};
        }
        lease->leaseId = response.lease_id();
        if (lease->Stopped()) {
            return DataFailure{"数据租约获取后期限已到或已取消"};
        }
        return DataReadLease(std::move(lease));
    } catch (const std::exception& error) {
        return DataFailure{"数据获取异常：" + std::string(error.what())};
    } catch (...) {
        return DataFailure{"数据获取发生未知异常"};
    }
}
std::variant<execution_contract::ExecutionPayload, DataFailure> DataClient::Materialize(
    execution_contract::ExecutionPayload payload, const std::string& resolverInstanceId, DataTimePoint deadline,
    std::function<bool()> stopRequested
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
    std::string bytes(payload.ByteSize(), '\0');
    DataDigest digest;
    std::size_t offset = 0;
    std::string error;
    while (offset < bytes.size()) {
        std::size_t read = 0;
        const auto length = std::min(kChunkBytes, bytes.size() - offset);
        if (!lease.Read(offset, bytes.data() + offset, length, read, error) || read != length) {
            return DataFailure{"数据获取未完成：" + error};
        }
        digest.Update(bytes.data() + offset, read);
        offset += read;
    }
    if (digest.Finish() != lease.Reference().sha256) {
        return DataFailure{"数据SHA-256校验失败"};
    }
    payload.body = std::move(bytes);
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

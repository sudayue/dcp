#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "data/DataClient.h"
#include "data/DataOptions.h"
#include "data/DataProducerRpc.h"
#include "infra/identity/Uuid.h"
#include "platform/node/DataResolverRpc.h"
#include "transport/ExecutionV7Codec.h"

namespace dcp::data {
namespace {
using namespace std::chrono_literals;
class AlteredDataRpc final : public v7::DataProducerService
{
public:
    explicit AlteredDataRpc(DataProducerRpc& source)
        : m_source(source)
    {
    }
    void Describe(
        google::protobuf::RpcController* controller, const v7::DataObjectRequest* request,
        v7::DataDescribeResponse* response, google::protobuf::Closure* done
    ) override
    {
        m_source.Describe(controller, request, response, done);
    }
    void Acquire(
        google::protobuf::RpcController* controller, const v7::DataAcquireRequest* request,
        v7::DataAcquireResponse* response, google::protobuf::Closure* done
    ) override
    {
        m_source.Acquire(controller, request, response, done);
    }
    void ReleaseLease(
        google::protobuf::RpcController* controller, const v7::DataReleaseRequest* request,
        v7::DataReleaseResponse* response, google::protobuf::Closure* done
    ) override
    {
        m_source.ReleaseLease(controller, request, response, done);
    }
    void ConsumePublication(
        google::protobuf::RpcController* controller, const v7::DataConsumeRequest* request,
        v7::DataConsumeResponse* response, google::protobuf::Closure* done
    ) override
    {
        m_source.ConsumePublication(controller, request, response, done);
    }
    void Read(
        google::protobuf::RpcController* controller, const v7::DataChunkRequest* request,
        v7::DataChunkResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        m_source.Read(controller, request, response, nullptr);
        if (response->succeeded() && !response->data().empty()) {
            if (truncate.load()) {
                response->mutable_data()->pop_back();
            }
            if (corrupt.load()) {
                response->mutable_data()->front() ^= 1;
            }
        }
    }
    std::atomic<bool> corrupt{false};
    std::atomic<bool> truncate{false};

private:
    DataProducerRpc& m_source;
};
class DataRpcTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-data-rpc-" + GenerateUuidV4());
        ProducerDataOptions options;
        options.storage.directory = m_directory;
        options.storage.minFreeBytes = 0;
        m_store = std::make_unique<ProducerDataStore>(m_producerId, options);
        m_dataRpc = std::make_unique<DataProducerRpc>(*m_store, m_producerId);
        m_altered = std::make_unique<AlteredDataRpc>(*m_dataRpc);
        ASSERT_EQ(m_producer.AddService(m_altered.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(m_producer.Start("127.0.0.1:0", nullptr), 0);
        m_producerEndpoint = "127.0.0.1:" + std::to_string(m_producer.listen_address().port);
        m_resolverRpc = std::make_unique<DataResolverRpc>(
            m_nodeId,
            [this](const DataReference& reference) -> std::optional<std::string> {
                ++m_resolutions;
                if (reference.nodeInstanceId != m_nodeId || reference.producerInstanceId != m_producerId) {
                    return std::nullopt;
                }
                std::this_thread::sleep_for(m_resolverDelay);
                return m_producerEndpoint;
            }
        );
        ASSERT_EQ(m_resolver.AddService(m_resolverRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(m_resolver.Start("127.0.0.1:0", nullptr), 0);
        m_client = std::make_unique<DataClient>("127.0.0.1:" + std::to_string(m_resolver.listen_address().port), 2);
    }
    void TearDown() override
    {
        if (m_client) {
            m_client->Close();
            EXPECT_TRUE(m_client->WaitDrained(2s));
        }
        m_producer.Stop(0);
        m_producer.Join();
        m_resolver.Stop(0);
        m_resolver.Join();
        m_store.reset();
        std::filesystem::remove_all(m_directory);
    }
    execution_contract::ExecutionPayload Publish(std::string bytes)
    {
        execution_contract::ExecutionPayload payload{
            "test.data", 1, execution_contract::PayloadEncoding::kProtobuf, std::move(bytes)
        };
        const auto failure = m_store->Externalize(
            payload, m_nodeId, std::chrono::steady_clock::now() + 2s, {}, std::nullopt,
            DataPublishMode::kDelegateConsumption
        );
        EXPECT_FALSE(failure);
        EXPECT_FALSE(payload.IsInline());
        return payload;
    }
    std::filesystem::path m_directory;
    std::string m_producerId = GenerateUuidV4();
    std::string m_nodeId = GenerateUuidV4();
    std::string m_producerEndpoint;
    std::unique_ptr<ProducerDataStore> m_store;
    std::unique_ptr<DataProducerRpc> m_dataRpc;
    std::unique_ptr<AlteredDataRpc> m_altered;
    std::unique_ptr<DataResolverRpc> m_resolverRpc;
    std::unique_ptr<DataClient> m_client;
    brpc::Server m_producer;
    brpc::Server m_resolver;
    std::atomic<int> m_resolutions{0};
    std::chrono::milliseconds m_resolverDelay{0};
};
class CompletionProbe final : public google::protobuf::Closure
{
public:
    explicit CompletionProbe(std::function<void()> probe)
        : m_probe(std::move(probe))
    {
    }
    void Run() override { m_probe(); }

private:
    std::function<void()> m_probe;
};
TEST_F(DataRpcTest, ChunkCompletionRetainsTransferPermitAndStorageBorrow)
{
    auto payload = Publish(std::string(kInlineBytes + 1, 'a'));
    const auto reference = *payload.Reference();
    auto acquired = m_store->Acquire(reference, std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(std::holds_alternative<std::string>(acquired));
    const auto leaseId = std::get<std::string>(acquired);
    DataProducerRpc rpc(*m_store, m_producerId, 1);
    v7::DataChunkRequest request;
    request.mutable_object()->set_protocol_version(7);
    request.mutable_object()->set_expected_instance_id(m_producerId);
    protocol::v7::WriteDataReference(reference, request.mutable_object()->mutable_reference());
    request.set_lease_id(leaseId);
    request.set_length(1);
    v7::DataChunkResponse response;
    bool completed = false;
    CompletionProbe done([&] {
        completed = true;
        EXPECT_TRUE(response.succeeded());
        EXPECT_EQ(rpc.Snapshot().serverTransfers, 1U);
        v7::DataChunkResponse concurrent;
        rpc.Read(nullptr, &request, &concurrent, nullptr);
        EXPECT_FALSE(concurrent.succeeded());
        EXPECT_TRUE(m_store->ReleaseSource(reference));
        EXPECT_TRUE(m_store->Release(reference, leaseId));
        EXPECT_GT(m_store->Snapshot().storage.usedBytes, 0U);
    });
    rpc.Read(nullptr, &request, &response, &done);
    EXPECT_TRUE(completed);
    EXPECT_EQ(rpc.Snapshot().serverTransfers, 0U);
    EXPECT_EQ(m_store->Snapshot().storage.usedBytes, 0U);
}

TEST_F(DataRpcTest, ResolverBindsOwnProducerAndNeverReusesEndpointForForeignIdentity)
{
    const auto payload = Publish(std::string(kInlineBytes + 1, 'x'));
    auto reference = *payload.Reference();
    reference.producerInstanceId = m_nodeId;
    bool queriedDirectory = false;
    const std::string endpoint = "127.0.0.1:12345";
    DataResolverRpc resolver(
        m_nodeId,
        [&](const DataReference&) -> std::optional<std::string> {
            queriedDirectory = true;
            return std::nullopt;
        },
        endpoint
    );
    v7::DataResolveRequest request;
    request.set_protocol_version(7);
    request.set_expected_instance_id(m_nodeId);
    protocol::v7::WriteDataReference(reference, request.mutable_reference());
    v7::DataResolveResponse own;
    resolver.Resolve(nullptr, &request, &own, nullptr);
    EXPECT_TRUE(own.resolved());
    EXPECT_EQ(own.endpoint(), endpoint);
    EXPECT_FALSE(queriedDirectory);
    reference.producerInstanceId = GenerateUuidV4();
    protocol::v7::WriteDataReference(reference, request.mutable_reference());
    v7::DataResolveResponse foreign;
    resolver.Resolve(nullptr, &request, &foreign, nullptr);
    EXPECT_FALSE(foreign.resolved());
    EXPECT_TRUE(queriedDirectory);
}

TEST_F(DataRpcTest, LargePayloadUsesDirectChunksAndReleasesSourceAfterVerifiedOwnedRead)
{
    const std::string bytes(2 * kChunkBytes + 9, '\0');
    auto payload = Publish(bytes);
    const auto result = m_client->Materialize(std::move(payload), m_nodeId, std::chrono::steady_clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<execution_contract::ExecutionPayload>(result));
    const auto& owned = std::get<execution_contract::ExecutionPayload>(result);
    EXPECT_TRUE(owned.IsInline());
    EXPECT_EQ(owned.InlineData(), bytes);
    EXPECT_EQ(m_resolutions.load(), 1);
    EXPECT_EQ(m_client->Snapshot().bytesRead, bytes.size());
    EXPECT_EQ(m_client->Snapshot().activeTransfers, 0U);
    EXPECT_EQ(m_store->Snapshot().objects, 0U);
    EXPECT_EQ(m_store->Snapshot().storage.usedBytes, 0U);
}
TEST_F(DataRpcTest, OrdinaryReadReleaseKeepsPublicationAndAllowsAnotherReader)
{
    auto payload = Publish(std::string(kInlineBytes + 1, 'x'));
    const auto reference = *payload.Reference();
    {
        auto first = m_client->Acquire(reference, m_nodeId, std::chrono::steady_clock::now() + 1s);
        ASSERT_TRUE(std::holds_alternative<DataReadLease>(first));
    }
    EXPECT_TRUE(m_store->Describe(reference));
    auto second = m_client->Acquire(reference, m_nodeId, std::chrono::steady_clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<DataReadLease>(second));
    auto& lease = std::get<DataReadLease>(second);
    ASSERT_TRUE(std::holds_alternative<std::string>(lease.ReadAll()));
    EXPECT_TRUE(m_store->Describe(reference));
    auto consumption = payload.TakeConsumption();
    ASSERT_TRUE(consumption);
    EXPECT_FALSE(lease.ConfirmConsumption(std::move(*consumption)));
    EXPECT_FALSE(m_store->Describe(reference));
    EXPECT_TRUE(std::holds_alternative<std::string>(lease.ReadAll()));
}
TEST_F(DataRpcTest, FailedConsumptionConfirmationKeepsVerifiedBytesAndPublicationUntilExpiry)
{
    const std::string bytes(kInlineBytes + 1, 'x');
    auto payload = Publish(bytes);
    const auto reference = *payload.Reference();
    auto consumption = payload.TakeConsumption();
    ASSERT_TRUE(consumption);
    consumption->token.assign(64, '0');
    auto result = m_client->Materialize(
        execution_contract::ExecutionPayload(std::move(*consumption)), m_nodeId, std::chrono::steady_clock::now() + 1s
    );
    ASSERT_TRUE(std::holds_alternative<execution_contract::ExecutionPayload>(result));
    EXPECT_EQ(std::get<execution_contract::ExecutionPayload>(result).InlineData(), bytes);
    EXPECT_EQ(m_client->Snapshot().consumptionFailures, 1U);
    EXPECT_EQ(m_client->Snapshot().activeTransfers, 0U);
    EXPECT_TRUE(m_store->Describe(reference));
    EXPECT_EQ(m_store->Snapshot().leases, 0U);
    m_store->Sweep(std::chrono::steady_clock::now() + 3s);
    EXPECT_EQ(m_store->Snapshot().storage.usedBytes, 0U);
}

TEST_F(DataRpcTest, ConsumptionRequiresMatchingExplicitTokenAndDoesNotReleaseReadLease)
{
    auto payload = Publish(std::string(kInlineBytes + 1, 'x'));
    const auto reference = *payload.Reference();
    auto acquired = m_client->Acquire(reference, m_nodeId, std::chrono::steady_clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<DataReadLease>(acquired));
    v7::DataConsumeRequest request;
    request.mutable_object()->set_protocol_version(7);
    request.mutable_object()->set_expected_instance_id(m_producerId);
    protocol::v7::WriteDataReference(reference, request.mutable_object()->mutable_reference());
    v7::DataConsumeResponse rejected;
    m_dataRpc->ConsumePublication(nullptr, &request, &rejected, nullptr);
    ASSERT_TRUE(rejected.has_error());
    EXPECT_EQ(rejected.error().code(), v7::DataError::UNAUTHORIZED);
    EXPECT_TRUE(m_store->Describe(reference));
    request.set_consumption_token(std::string(64, '0'));
    m_dataRpc->ConsumePublication(nullptr, &request, &rejected, nullptr);
    EXPECT_EQ(rejected.error().code(), v7::DataError::UNAUTHORIZED);
    EXPECT_TRUE(m_store->Describe(reference));
    request.set_consumption_token(*payload.ConsumptionToken());
    v7::DataConsumeResponse accepted;
    m_dataRpc->ConsumePublication(nullptr, &request, &accepted, nullptr);
    EXPECT_EQ(accepted.disposition(), v7::DataConsumeResponse::CONSUMED);
    EXPECT_EQ(m_store->Snapshot().leases, 1U);
    EXPECT_TRUE(std::holds_alternative<std::string>(std::get<DataReadLease>(acquired).ReadAll()));
    v7::DataConsumeResponse repeated;
    m_dataRpc->ConsumePublication(nullptr, &request, &repeated, nullptr);
    EXPECT_EQ(repeated.disposition(), v7::DataConsumeResponse::ALREADY_ABSENT);
}
TEST_F(DataRpcTest, DigestAndLengthFailuresReleaseActualStorageAndTransferPermits)
{
    m_altered->corrupt = true;
    auto result = m_client->Materialize(
        Publish(std::string(kInlineBytes + 1, 'a')), m_nodeId, std::chrono::steady_clock::now() + 1s
    );
    ASSERT_TRUE(std::holds_alternative<DataFailure>(result));
    EXPECT_NE(std::get<DataFailure>(result).message.find("SHA-256"), std::string::npos);
    EXPECT_EQ(m_store->Snapshot().storage.usedBytes, kInlineBytes + 1);
    m_altered->corrupt = false;
    m_altered->truncate = true;
    result = m_client->Materialize(
        Publish(std::string(kInlineBytes + 1, 'b')), m_nodeId, std::chrono::steady_clock::now() + 1s
    );
    EXPECT_TRUE(std::holds_alternative<DataFailure>(result));
    EXPECT_EQ(m_client->Snapshot().activeTransfers, 0U);
    EXPECT_EQ(m_store->Snapshot().storage.usedBytes, 2 * (kInlineBytes + 1));
}
TEST_F(DataRpcTest, CapacityAndProducerDeathNeverBecomeEmptySuccessfulData)
{
    const auto payload = Publish(std::string(kInlineBytes + 1, 'x'));
    const auto& reference = *payload.Reference();
    auto first = m_client->Acquire(reference, m_nodeId, std::chrono::steady_clock::now() + 1s);
    auto second = m_client->Acquire(reference, m_nodeId, std::chrono::steady_clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<DataReadLease>(first));
    ASSERT_TRUE(std::holds_alternative<DataReadLease>(second));
    EXPECT_TRUE(std::holds_alternative<DataFailure>(
        m_client->Acquire(reference, m_nodeId, std::chrono::steady_clock::now() + 1s)
    ));
    EXPECT_EQ(m_client->Snapshot().activeTransfers, 2U);
    first = DataFailure{dcp::data::DataCode::kStorageFailure, "释放第一个租约"};
    second = DataFailure{dcp::data::DataCode::kStorageFailure, "释放第二个租约"};
    EXPECT_EQ(m_client->Snapshot().activeTransfers, 0U);
    const auto dead = Publish(std::string(kInlineBytes + 1, 'd'));
    m_producer.Stop(0);
    m_producer.Join();
    auto result =
        m_client->Materialize(dead.MakeReadOnlyReference(), m_nodeId, std::chrono::steady_clock::now() + 100ms);
    EXPECT_TRUE(std::holds_alternative<DataFailure>(result));
    EXPECT_EQ(m_client->Snapshot().activeTransfers, 0U);
}
TEST_F(DataRpcTest, ResolutionAndFetchShareRemainingDeadlineAndFenceOldProcess)
{
    const auto payload = Publish(std::string(kInlineBytes + 1, 'x'));
    auto wrong = payload.MakeReadOnlyReference();
    auto foreignReference = *wrong.Reference();
    foreignReference.producerInstanceId = GenerateUuidV4();
    wrong = execution_contract::ExecutionPayload(std::move(foreignReference));
    EXPECT_TRUE(std::holds_alternative<DataFailure>(
        m_client->Materialize(std::move(wrong), m_nodeId, std::chrono::steady_clock::now() + 1s)
    ));
    EXPECT_TRUE(std::holds_alternative<DataFailure>(
        m_client->Materialize(payload.MakeReadOnlyReference(), GenerateUuidV4(), std::chrono::steady_clock::now() + 1s)
    ));
    m_resolverDelay = 40ms;
    auto result =
        m_client->Materialize(payload.MakeReadOnlyReference(), m_nodeId, std::chrono::steady_clock::now() + 10ms);
    EXPECT_TRUE(std::holds_alternative<DataFailure>(result));
    EXPECT_EQ(m_store->Snapshot().leases, 0U);
    EXPECT_EQ(m_client->Snapshot().activeTransfers, 0U);
}
}  // namespace
}  // namespace dcp::data

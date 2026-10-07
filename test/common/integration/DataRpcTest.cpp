#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Identity/Uuid.h"
#include "common/Data/rpc/DataClient.h"
#include "common/Data/rpc/DataRpc.h"

namespace dcp::data {
namespace {
using namespace std::chrono_literals;
class AlteredDataRpc final : public v4::DataProducerService
{
public:
    explicit AlteredDataRpc(DataProducerRpc& source)
        : m_source(source)
    {
    }
    void Describe(
        google::protobuf::RpcController* controller, const v4::DataObjectRequest* request,
        v4::DataDescribeResponse* response, google::protobuf::Closure* done
    ) override
    {
        m_source.Describe(controller, request, response, done);
    }
    void Acquire(
        google::protobuf::RpcController* controller, const v4::DataAcquireRequest* request,
        v4::DataAcquireResponse* response, google::protobuf::Closure* done
    ) override
    {
        m_source.Acquire(controller, request, response, done);
    }
    void Release(
        google::protobuf::RpcController* controller, const v4::DataReleaseRequest* request,
        v4::DataReleaseResponse* response, google::protobuf::Closure* done
    ) override
    {
        m_source.Release(controller, request, response, done);
    }
    void Read(
        google::protobuf::RpcController* controller, const v4::DataChunkRequest* request,
        v4::DataChunkResponse* response, google::protobuf::Closure* done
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
        const auto failure = m_store->Externalize(payload, m_nodeId, DataTimePoint::clock::now() + 2s);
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
TEST_F(DataRpcTest, LargePayloadUsesDirectChunksAndReleasesSourceAfterVerifiedOwnedRead)
{
    const std::string bytes(2 * kChunkBytes + 9, '\0');
    auto payload = Publish(bytes);
    const auto result = m_client->Materialize(std::move(payload), m_nodeId, DataTimePoint::clock::now() + 1s);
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
TEST_F(DataRpcTest, DigestAndLengthFailuresReleaseActualStorageAndTransferPermits)
{
    m_altered->corrupt = true;
    auto result =
        m_client->Materialize(Publish(std::string(kInlineBytes + 1, 'a')), m_nodeId, DataTimePoint::clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<DataFailure>(result));
    EXPECT_NE(std::get<DataFailure>(result).message.find("SHA-256"), std::string::npos);
    EXPECT_EQ(m_store->Snapshot().storage.usedBytes, 0U);
    m_altered->corrupt = false;
    m_altered->truncate = true;
    result =
        m_client->Materialize(Publish(std::string(kInlineBytes + 1, 'b')), m_nodeId, DataTimePoint::clock::now() + 1s);
    EXPECT_TRUE(std::holds_alternative<DataFailure>(result));
    EXPECT_EQ(m_client->Snapshot().activeTransfers, 0U);
    EXPECT_EQ(m_store->Snapshot().storage.usedBytes, 0U);
}
TEST_F(DataRpcTest, CapacityAndProducerDeathNeverBecomeEmptySuccessfulData)
{
    const auto payload = Publish(std::string(kInlineBytes + 1, 'x'));
    const auto& reference = *payload.Reference();
    auto first = m_client->Acquire(reference, m_nodeId, DataTimePoint::clock::now() + 1s);
    auto second = m_client->Acquire(reference, m_nodeId, DataTimePoint::clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<DataReadLease>(first));
    ASSERT_TRUE(std::holds_alternative<DataReadLease>(second));
    EXPECT_TRUE(
        std::holds_alternative<DataFailure>(m_client->Acquire(reference, m_nodeId, DataTimePoint::clock::now() + 1s))
    );
    EXPECT_EQ(m_client->Snapshot().activeTransfers, 2U);
    first = DataFailure{"释放第一个租约"};
    second = DataFailure{"释放第二个租约"};
    EXPECT_EQ(m_client->Snapshot().activeTransfers, 0U);
    const auto dead = Publish(std::string(kInlineBytes + 1, 'd'));
    m_producer.Stop(0);
    m_producer.Join();
    auto result = m_client->Materialize(dead, m_nodeId, DataTimePoint::clock::now() + 100ms);
    EXPECT_TRUE(std::holds_alternative<DataFailure>(result));
    EXPECT_EQ(m_client->Snapshot().activeTransfers, 0U);
}
TEST_F(DataRpcTest, ResolutionAndFetchShareRemainingDeadlineAndFenceOldProcess)
{
    const auto payload = Publish(std::string(kInlineBytes + 1, 'x'));
    auto wrong = payload;
    std::get<DataReference>(wrong.body).producerInstanceId = GenerateUuidV4();
    EXPECT_TRUE(
        std::holds_alternative<DataFailure>(m_client->Materialize(wrong, m_nodeId, DataTimePoint::clock::now() + 1s))
    );
    EXPECT_TRUE(std::holds_alternative<DataFailure>(
        m_client->Materialize(payload, GenerateUuidV4(), DataTimePoint::clock::now() + 1s)
    ));
    m_resolverDelay = 40ms;
    auto result = m_client->Materialize(payload, m_nodeId, DataTimePoint::clock::now() + 10ms);
    EXPECT_TRUE(std::holds_alternative<DataFailure>(result));
    EXPECT_EQ(m_store->Snapshot().leases, 0U);
    EXPECT_EQ(m_client->Snapshot().activeTransfers, 0U);
}
}  // namespace
}  // namespace dcp::data
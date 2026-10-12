#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "plugins/framework/execution/PluginTaskRpcBinding.h"
#include "plugins/framework/execution/PluginTaskSubscription.h"
#include "support/ExecutionFixture.h"
#include "support/SubscriptionNode.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskInvocationClient.h"
#include "transport/TaskStream.h"

namespace dcp::plugin {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using execution_contract::ExecutionCode;

using test::SubscriptionNode;

struct ExecutionGate
{
    std::mutex mutex;
    std::condition_variable changed;
    bool blocked = false;
    bool throwOnExecution = false;
};

class SubscriptionExecutor final : public PluginExecutor
{
public:
    SubscriptionExecutor(std::shared_ptr<std::atomic<int>> calls, std::shared_ptr<ExecutionGate> gate)
        : m_calls(std::move(calls))
        , m_gate(std::move(gate))
    {
    }
    ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext&) override
    {
        ++*m_calls;
        std::unique_lock<std::mutex> lock(m_gate->mutex);
        m_gate->changed.wait(lock, [&] { return !m_gate->blocked; });
        if (m_gate->throwOnExecution) {
            throw std::runtime_error("模拟算法异常");
        }
        return ExecutorOutcome::Succeeded(request.input.Bytes());
    }

private:
    std::shared_ptr<std::atomic<int>> m_calls;
    std::shared_ptr<ExecutionGate> m_gate;
};

class PluginTaskSubscriptionTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-subscriber-" + GenerateUuidV4());
        auto files = [&](const char* name) {
            storage::FileStoreOptions options;
            options.directory = m_directory / name;
            options.minFreeBytes = 0;
            options.maxTotalBytes = 16 * payload::kChunkBytes;
            options.maxFileBytes = 4 * payload::kChunkBytes;
            return std::make_shared<storage::FileStore>(options);
        };
        m_sourceStreams = std::make_shared<TaskStream>(TaskStreamOptions{files("source")});
        m_streams = std::make_shared<TaskStream>(TaskStreamOptions{files("plugin")});
        m_node = std::make_unique<SubscriptionNode>(m_sourceStreams);
        m_instance = GenerateUuidV4();
        m_client = std::make_shared<TaskInvocationClient>(m_node->Endpoint(), BindPluginTaskRpc(), m_instance);
        m_shutdown = std::make_shared<PluginShutdown>();
        m_calls = std::make_shared<std::atomic<int>>(0);
        m_gate = std::make_shared<ExecutionGate>();
        m_descriptor = test::TestDescriptor();
        m_descriptor.limits = {1, 1, 4 * payload::kChunkBytes, 4 * payload::kChunkBytes, 4 * payload::kChunkBytes};
        ComputeRuntimeOptions options;
        options.instanceId = m_instance;
        options.maxRunning = 1;
        options.maxQueued = 1;
        options.maxQueuedBytes = m_descriptor.limits.maxQueuedBytes;
        options.maxPayloadBytes = m_descriptor.limits.maxInputBytes;
        options.maxResultBytes = m_descriptor.limits.maxResultBytes;
        options.shutdown = m_shutdown;
        options.executionTimeout = 0ms;
        m_runtime = std::make_unique<PluginRuntime>(
            std::make_unique<SubscriptionExecutor>(m_calls, m_gate), options, m_descriptor, "订阅测试",
            [client = m_client](execution_contract::ExecutionAuthorization& metadata) {
                return client->AuthorizeExecution(metadata, metadata.binding.nodeInstanceId);
            }
        );
    }
    void TearDown() override
    {
        {
            std::lock_guard<std::mutex> lock(m_gate->mutex);
            m_gate->blocked = false;
            m_gate->changed.notify_all();
        }
        m_shutdown->Request(2s);
        if (m_subscription) {
            m_subscription->CloseFetch();
        }
        m_runtime->RequestStop();
        m_streams->Close();
        m_sourceStreams->Close();
        EXPECT_TRUE(m_streams->WaitDrained(2s));
        EXPECT_TRUE(m_sourceStreams->WaitDrained(2s));
        EXPECT_TRUE(m_runtime->WaitStopped());
        if (m_subscription) {
            EXPECT_TRUE(m_subscription->WaitDrained(2s));
            m_subscription.reset();
        }
        m_client->Close();
        EXPECT_TRUE(m_client->WaitDrained(2s));
        m_runtime.reset();
        m_client.reset();
        m_node.reset();
        m_streams.reset();
        m_sourceStreams.reset();
        std::filesystem::remove_all(m_directory);
    }
    execution_contract::ExecutionAuthorization Publish(
        std::string bytes, std::size_t maxResultBytes = 4 * payload::kChunkBytes, std::uint64_t timeoutMs = 3000
    )
    {
        execution_contract::ExecutionAuthorization metadata;
        metadata.selection = {m_descriptor.release, "echo.copy"};
        const auto task = GenerateUuidV4();
        metadata.binding = {task, task, GenerateUuidV4(), m_node->instanceId, m_instance};
        metadata.requestId = GenerateUuidV4();
        metadata.remainingTimeoutMs = timeoutMs;
        metadata.maxResultBytes = maxResultBytes;
        metadata.inputBytes = bytes.size();
        metadata.inputEncoding = PayloadEncoding::kProtobuf;
        metadata.requesterInstanceId = m_node->instanceId;
        m_node->Publish(metadata, std::move(bytes));
        return metadata;
    }
    void Start(std::size_t maxLiveSessions = 1)
    {
        PluginTaskSubscriptionOptions options;
        options.platformEndpoint = m_node->Endpoint();
        options.pluginEndpoint = "127.0.0.1:19999";
        options.instanceId = m_instance;
        options.maxLiveSessions = maxLiveSessions;
        options.shutdown = m_shutdown;
        options.retryBackoff = 10ms;
        m_subscription = std::make_unique<PluginTaskSubscription>(*m_runtime, m_streams, std::move(options));
        ASSERT_TRUE(m_subscription->Start());
    }
    std::filesystem::path m_directory;
    std::shared_ptr<TaskStream> m_streams;
    std::shared_ptr<TaskStream> m_sourceStreams;
    std::unique_ptr<SubscriptionNode> m_node;
    std::shared_ptr<TaskInvocationClient> m_client;
    std::shared_ptr<PluginShutdown> m_shutdown;
    std::shared_ptr<std::atomic<int>> m_calls;
    std::shared_ptr<ExecutionGate> m_gate;
    std::string m_instance;
    PluginDefinition m_descriptor;
    std::unique_ptr<PluginRuntime> m_runtime;
    std::unique_ptr<PluginTaskSubscription> m_subscription;
};

TEST_F(PluginTaskSubscriptionTest, FetchesCompleteLargeBodyAuthorizesOnceAndReportsOwnedResult)
{
    const std::string bytes(payload::kChunkBytes + 19, 's');
    Publish(bytes);
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    auto outcome = result.get();
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    auto& success = std::get<TaskSuccess>(outcome.value);
    EXPECT_FALSE(success.result.IsMemory());
    auto received = std::move(success.result).TakeBytes(bytes.size());
    ASSERT_TRUE(std::holds_alternative<std::string>(received));
    EXPECT_EQ(std::get<std::string>(received), bytes);
    ASSERT_TRUE(m_node->Wait([&] { return m_node->reports.load() == 1; }));
    EXPECT_EQ(m_calls->load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
    EXPECT_EQ(m_node->connections.load(), 1);
}

TEST_F(PluginTaskSubscriptionTest, LostReportConfirmationQueriesOriginalTaskWithoutReexecuting)
{
    m_node->dropFirstReport = true;
    m_node->applyDroppedReport = true;
    Publish(std::string("A\0\xffZ", 4));
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    auto outcome = result.get();
    ASSERT_TRUE(outcome.IsSucceeded());
    auto bytes = std::move(std::get<TaskSuccess>(outcome.value).result).TakeBytes(4);
    ASSERT_TRUE(std::holds_alternative<std::string>(bytes));
    EXPECT_EQ(std::get<std::string>(bytes), std::string("A\0\xffZ", 4));
    ASSERT_TRUE(m_node->Wait([&] { return m_node->queries.load() >= 1; }));
    EXPECT_EQ(m_calls->load(), 1);
    EXPECT_EQ(m_node->reports.load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
}

TEST_F(PluginTaskSubscriptionTest, LostFetchReplyQueriesSameOfferAndExecutesOnlyOnce)
{
    m_node->dropFirstFetch = true;
    Publish("original-offer");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    auto outcome = result.get();
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    auto bytes = std::move(std::get<TaskSuccess>(outcome.value).result).TakeBytes(64);
    ASSERT_TRUE(std::holds_alternative<std::string>(bytes));
    EXPECT_EQ(std::get<std::string>(bytes), "original-offer");
    EXPECT_GE(m_node->offerQueries.load(), 1);
    EXPECT_EQ(m_node->connections.load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
    EXPECT_EQ(m_calls->load(), 1);
}

TEST_F(PluginTaskSubscriptionTest, LostAuthorizationReplyQueriesOriginalGrantWithoutAuthorizingAgain)
{
    m_node->dropFirstAuthorization = true;
    Publish("original-authorization");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    auto outcome = result.get();
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_GE(m_node->queries.load(), 1);
    EXPECT_EQ(m_node->connections.load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
    EXPECT_EQ(m_calls->load(), 1);
}

TEST_F(PluginTaskSubscriptionTest, UnconfirmedReportKeepsBoundedSlotAndReconfirmsReceivedResult)
{
    m_node->rejectReports = true;
    Publish("opaque");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    ASSERT_TRUE(m_node->Wait([&] { return m_node->queries.load() >= 1; }));
    EXPECT_EQ(m_subscription->Snapshot().liveTransfers, 1U);
    EXPECT_EQ(m_node->fetches.load(), 1);
    m_node->rejectReports = false;
    ASSERT_TRUE(m_node->Wait([&] { return m_node->reports.load() >= 2; }));
    EXPECT_EQ(m_calls->load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
}

TEST_F(PluginTaskSubscriptionTest, StopCancelsThirtySecondFetchWithoutWaitingForLongPoll)
{
    Start();
    ASSERT_TRUE(m_node->Wait([&] { return m_node->fetches.load() == 1; }));
    const auto started = Clock::now();
    m_shutdown->Request(1s);
    m_subscription->CloseFetch();
    EXPECT_TRUE(m_subscription->WaitDrained(500ms));
    EXPECT_LT(Clock::now() - started, 1s);
    EXPECT_EQ(m_calls->load(), 0);
}

TEST_F(PluginTaskSubscriptionTest, RejectsWrongInstanceBeforeInputOrAuthorization)
{
    m_node->wrongPluginInstance = true;
    Publish("opaque");
    Start();
    ASSERT_TRUE(m_node->Wait([&] { return m_node->offerQueries.load() >= 1; }));
    EXPECT_EQ(m_calls->load(), 0);
    EXPECT_EQ(m_node->authorizations.load(), 0);
    EXPECT_EQ(m_node->connections.load(), 0);
}

TEST_F(PluginTaskSubscriptionTest, RejectsUnknownOutputEncodingBeforeInputOrAuthorization)
{
    m_node->unknownOutputEncoding = 255;
    Publish("opaque");
    Start();
    ASSERT_TRUE(m_node->Wait([&] { return m_node->offerQueries.load() >= 1; }));
    EXPECT_EQ(m_calls->load(), 0);
    EXPECT_EQ(m_node->authorizations.load(), 0);
    EXPECT_EQ(m_node->connections.load(), 0);
}

TEST_F(PluginTaskSubscriptionTest, RejectsDifferentReleaseBeforeReadingCompleteBodyOrAuthorizing)
{
    auto metadata = Publish("opaque");
    metadata.selection.release.packageDigest.assign(64, 'b');
    m_node->Publish(metadata, "opaque");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kNotFound);
    EXPECT_TRUE(outcome.WasNotStarted());
    EXPECT_EQ(m_calls->load(), 0);
    EXPECT_EQ(m_node->authorizations.load(), 0);
    EXPECT_EQ(m_streams->Snapshot().receivers, 0U);
    EXPECT_TRUE(m_node->Wait([&] { return m_node->reports.load() >= 1; }));
}

TEST_F(PluginTaskSubscriptionTest, AcknowledgementDuringFetchDoesNotLoseTheNextPublishedTask)
{
    m_gate->blocked = true;
    Publish("first");
    auto firstResult = m_node->result->get_future();
    Start(2);
    ASSERT_TRUE(m_node->Wait([&] { return m_node->fetches.load() >= 2; }));
    {
        std::lock_guard<std::mutex> lock(m_gate->mutex);
        m_gate->blocked = false;
        m_gate->changed.notify_all();
    }
    ASSERT_EQ(firstResult.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(firstResult.get().IsSucceeded());
    ASSERT_TRUE(m_node->Wait([&] { return m_node->reports.load() >= 1; }));
    m_node->result = std::make_shared<std::promise<TaskOutcome>>();
    auto secondResult = m_node->result->get_future();
    Publish("second");
    ASSERT_EQ(secondResult.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(secondResult.get().IsSucceeded());
    EXPECT_EQ(m_calls->load(), 2);
    EXPECT_EQ(m_node->authorizations.load(), 2);
    EXPECT_EQ(m_node->connections.load(), 2);
}

TEST_F(PluginTaskSubscriptionTest, AuthorizationDenialAndResultBudgetNeverManufactureSuccess)
{
    m_node->denyAuthorization = true;
    Publish("opaque", 5);
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_FALSE(outcome.IsSucceeded());
    EXPECT_TRUE(outcome.WasNotStarted());
    EXPECT_EQ(m_calls->load(), 0);
    EXPECT_EQ(m_node->authorizations.load(), 1);
}

TEST_F(PluginTaskSubscriptionTest, ActualResultOverBudgetIsDeliveredAsFailure)
{
    Publish("opaque", 5);
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_FALSE(outcome.IsSucceeded());
    EXPECT_EQ(m_calls->load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
}

TEST_F(PluginTaskSubscriptionTest, DeadlineClosesCommunicationButKeepsNonCooperativeExecutionAlive)
{
    m_gate->blocked = true;
    Publish("opaque", 1024, 100);
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_EQ(m_runtime->Snapshot().compute.running, 1U);
    EXPECT_GT(m_runtime->Snapshot().admission.sessions, 0U);
    EXPECT_EQ(m_calls->load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
    {
        std::lock_guard<std::mutex> lock(m_gate->mutex);
        m_gate->blocked = false;
        m_gate->changed.notify_all();
    }
}

TEST_F(PluginTaskSubscriptionTest, AlgorithmExceptionBecomesFailureWithOneExecutionAndAuthorization)
{
    m_gate->throwOnExecution = true;
    Publish("opaque");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_FALSE(outcome.IsSucceeded());
    EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(m_calls->load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
}

TEST_F(PluginTaskSubscriptionTest, OptionalAuthorizationQueryBindingMustMatchTheExplicitDescriptorContract)
{
    auto binding = BindPluginTaskRpc();
    binding.queryTaskDelivery = binding.authorizeExecution;
    EXPECT_THROW(TaskInvocationClient(m_node->Endpoint(), binding, m_instance), std::invalid_argument);
    binding = BindPluginTaskRpc();
    binding.queryTaskDelivery = nullptr;
    EXPECT_NO_THROW(TaskInvocationClient(m_node->Endpoint(), binding, m_instance));
}
}  // namespace
}  // namespace dcp::plugin

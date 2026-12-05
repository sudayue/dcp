#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "../AbiTestFixture.h"
#include "../PluginTestFixture.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/delivery/PluginRuntimeRpc.h"
#include "plugins/framework/delivery/PluginTaskDelivery.h"
#include "plugins/framework/delivery/PluginTaskRpcBinding.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "support/DirectDeliveryNode.h"
#include "support/ExecutionFixture.h"
#include "support/ScopeExit.h"
#include "support/TaskStreamTestPeer.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskInvocationClient.h"
#include "transport/TaskStream.h"

namespace dcp::plugin {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using execution_contract::ExecutionCode;

using test::DirectDeliveryNode;

struct ExecutionGate
{
    std::mutex mutex;
    std::condition_variable changed;
    bool blocked = false;
    bool throwOnExecution = false;
};

class DeliveryExecutor final
{
public:
    DeliveryExecutor(std::shared_ptr<std::atomic<int>> calls, std::shared_ptr<ExecutionGate> gate)
        : m_calls(std::move(calls))
        , m_gate(std::move(gate))
    {
    }
    int32_t Execute(const dcp_plugin_call& call, dcp_plugin_buffer& output)
    {
        ++*m_calls;
        std::unique_lock<std::mutex> lock(m_gate->mutex);
        m_gate->changed.wait(lock, [&] { return !m_gate->blocked; });
        if (m_gate->throwOnExecution) {
            throw std::runtime_error("模拟算法异常");
        }
        return test_fixture::ReturnBytes(output, std::string(View(call.input)));
    }

private:
    std::shared_ptr<std::atomic<int>> m_calls;
    std::shared_ptr<ExecutionGate> m_gate;
};

/** @brief 可按任务阻塞确认；非指定成功任务持续慢失败，以核对新旧记录的公平调度。 */
class ConfirmationNode final : public dcp::task::PluginTaskService
{
public:
    void ReportTaskResult(
        google::protobuf::RpcController* controller, const dcp::task::ReportTaskResultRequest* request,
        dcp::execution::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_accepted(Confirm(*controller, request->task_id()));
    }
    void QueryTaskDelivery(
        google::protobuf::RpcController* controller, const dcp::task::QueryTaskDeliveryRequest* request,
        dcp::task::QueryTaskDeliveryResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        if (Confirm(*controller, request->task_id())) {
            response->set_state(dcp::task::RESULT_CONFIRMED);
        }
    }
    void Release()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_released = true;
        m_changed.notify_all();
    }
    void Hold(const std::string& taskId)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_heldTask = taskId;
    }
    void ReleaseHeld()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_heldTask.clear();
        m_changed.notify_all();
    }
    void Finish()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_released = true;
        m_finish = true;
        m_changed.notify_all();
    }
    bool WaitAttempts(std::size_t count)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, 3s, [&] { return m_attempts.size() >= count; });
    }
    std::vector<std::string> Attempts()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_attempts;
    }
    std::string successfulTask;

private:
    bool Confirm(google::protobuf::RpcController& controller, const std::string& taskId)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_attempts.push_back(taskId);
        m_changed.notify_all();
        m_changed.wait(lock, [&] { return m_released; });
        m_changed.wait(lock, [&] { return m_finish || taskId != m_heldTask; });
        if (m_finish || taskId == successfulTask) {
            return true;
        }
        // 20ms 严格超过夹具的 10ms 退避；是否访问第三项由顺序断言，而非总运行时间判定。
        if (m_changed.wait_for(lock, 20ms, [&] { return m_finish; })) {
            return true;
        }
        controller.SetFailed("模拟持续缓慢的确认失败");
        return false;
    }
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::vector<std::string> m_attempts;
    std::string m_heldTask;
    bool m_released = false;
    bool m_finish = false;
};

class PluginTaskDeliveryTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-delivery-" + GenerateUuidV4());
        auto files = [&](const char* name) {
            storage::FileStoreOptions options;
            options.directory = m_directory / name;
            options.minFreeSize = 0;
            options.maxTotalSize = 16 * payload::kChunkBytes;
            options.maxFileSize = 4 * payload::kChunkBytes;
            return std::make_shared<storage::FileStore>(options);
        };
        m_sourceStreams = std::make_shared<TaskStream>(TaskStreamOptions{files("source")});
        m_streams = std::make_shared<TaskStream>(TaskStreamOptions{files("plugin")});
        m_node = std::make_unique<DirectDeliveryNode>(m_sourceStreams);
        m_instance = GenerateUuidV4();
        m_client = std::make_shared<TaskInvocationClient>(m_node->Endpoint(), BindPluginTaskRpc(), m_instance);
        m_calls = std::make_shared<std::atomic<int>>(0);
        m_gate = std::make_shared<ExecutionGate>();
        m_descriptor = test::TestDescriptor();
        m_descriptor.publishedLimits = {
            1, 1, 4 * payload::kChunkBytes, 4 * payload::kChunkBytes, 4 * payload::kChunkBytes
        };
        ConfigureRuntime(4 * payload::kChunkBytes);
    }
    void ConfigureRuntime(std::size_t resultLimit, decltype(PluginRuntimeOptions::authorize) authorize = {})
    {
        if (m_runtime) {
            m_runtime->RequestStop();
            EXPECT_TRUE(m_runtime->WaitStopped());
            m_runtime.reset();
        }
        m_shutdown = std::make_shared<PluginShutdown>();
        m_node->maxResultSize = resultLimit;
        PluginRuntimeOptions runtime;
        runtime.configuration.execution = test_fixture::Configuration(m_descriptor);
        runtime.configuration.instanceId = m_instance;
        runtime.configuration.instanceName = "直接交付测试";
        runtime.configuration.execution.executionTimeout = 0ms;
        runtime.configuration.execution.maxLiveSessions = 2;
        runtime.configuration.execution.author.operations.front().maxResultBytes = resultLimit;
        runtime.configuration.execution.maxRetainedInputBytes = 8 * payload::kChunkBytes;
        runtime.configuration.execution.maxCallInputBytes = runtime.configuration.execution.maxRetainedInputBytes;
        runtime.shutdown = m_shutdown;
        if (authorize) {
            runtime.authorize = std::move(authorize);
        } else {
            runtime.authorize = [client = m_client](
                                    const execution_contract::ExecutionReference& reference, auto& deadline
                                ) { return client->ClaimExecution(reference, deadline); };
        }
        m_runtime = std::make_unique<PluginRuntime>(
            test_fixture::MakeAbiPlugin(
                m_descriptor,
                [executor = DeliveryExecutor(m_calls, m_gate)](auto& call, auto& output) mutable {
                    return executor.Execute(call, output);
                }
            ),
            std::move(runtime)
        );
    }
    void TearDown() override
    {
        if (m_gate) {
            std::lock_guard<std::mutex> lock(m_gate->mutex);
            m_gate->blocked = false;
            m_gate->changed.notify_all();
        }
        if (m_shutdown) {
            m_shutdown->Request(2s);
        }
        if (m_delivery) {
            m_delivery->CloseAdmission();
        }
        if (m_runtime) {
            m_runtime->RequestStop();
        }
        if (m_streams) {
            m_streams->Close();
            test::RequireTestDrain(m_streams->WaitDrained(2s), "插件交付执行流");
        }
        if (m_sourceStreams) {
            m_sourceStreams->Close();
            test::RequireTestDrain(m_sourceStreams->WaitDrained(2s), "插件交付来源流");
        }
        if (m_runtime) {
            test::RequireTestDrain(m_runtime->WaitStopped(), "插件交付运行时");
        }
        if (m_delivery) {
            test::RequireTestDrain(m_delivery->WaitDrained(2s), "插件交付结果确认");
        }
        if (m_client) {
            m_client->Close();
            test::RequireTestDrain(m_client->WaitDrained(2s), "插件交付控制客户端");
        }
        // 已接管结果的确认独立于执行流关闭；先排空插件确认，再停止其借用的节点服务。
        if (m_node) {
            m_node->Close();
            test::RequireTestDrain(m_node->WaitDrained(2s), "插件交付来源回调");
        }
        m_server.Stop(0);
        m_server.Join();
        m_rpc.reset();
        m_delivery.reset();
        m_channel.reset();
        m_runtime.reset();
        m_client.reset();
        m_node.reset();
        m_streams.reset();
        m_sourceStreams.reset();
        std::filesystem::remove_all(m_directory);
    }
    execution_contract::ExecutionAssignment Publish(std::string bytes, std::uint64_t timeout = 3000)
    {
        execution_contract::ExecutionAssignment metadata;
        metadata.selection = {m_descriptor.contract.release, "echo.copy"};
        const auto task = GenerateUuidV4();
        metadata.binding = {task, task, GenerateUuidV4(), m_node->instanceId, m_instance};
        metadata.requestId = GenerateUuidV4();
        metadata.selectedOutputEncoding = m_descriptor.contract.operations.front().outputEncoding;
        m_node->taskTimeout = std::chrono::milliseconds(timeout);
        m_node->Publish(metadata, std::move(bytes));
        return metadata;
    }
    void Start(std::size_t maxLiveSessions = 1, const std::string& confirmationEndpoint = {})
    {
        PluginTaskDeliveryOptions options;
        options.platformEndpoint = confirmationEndpoint.empty() ? m_node->Endpoint() : confirmationEndpoint;
        options.instanceId = m_instance;
        options.maxLiveSessions = maxLiveSessions;
        options.shutdown = m_shutdown;
        options.retryBackoff = 10ms;
        m_delivery = std::make_unique<PluginTaskDelivery>(*m_runtime, m_streams, std::move(options));
        ASSERT_TRUE(m_delivery->Start());
        m_rpc = std::make_unique<PluginRuntimeRpc>(*m_runtime, m_delivery.get());
        ASSERT_TRUE(m_rpc->RegisterServices(m_server));
        ASSERT_EQ(m_server.Start("127.0.0.1:0", nullptr), 0);
        m_channel = std::make_shared<brpc::Channel>();
        brpc::ChannelOptions channel;
        channel.max_retry = 0;
        channel.timeout_ms = 3000;
        ASSERT_EQ(
            m_channel->Init(("127.0.0.1:" + std::to_string(m_server.listen_address().port)).c_str(), &channel), 0
        );
        m_node->SetPluginEndpoint("127.0.0.1:" + std::to_string(m_server.listen_address().port));
    }
    std::future<TaskOutcome> Attempt(execution_contract::ExecutionAssignment assignment, std::string bytes)
    {
        auto completed = std::make_shared<std::promise<TaskOutcome>>();
        auto result = completed->get_future();
        TaskStreamContract contract;
        contract.request.requestId = assignment.requestId;
        contract.selection = assignment.selection;
        contract.inputEncoding = PayloadEncoding::kProtobuf;
        contract.outputEncoding = PayloadEncoding::kProtobuf;
        contract.pluginInstanceId = assignment.binding.pluginInstanceId;
        contract.request.inputSize = bytes.size();
        contract.request.maxInputSize = m_descriptor.publishedLimits.maxInputBytes;
        contract.request.maxResultSize =
            m_runtime->Configuration().execution.author.FindOperation(assignment.selection.operation)->maxResultBytes;
        contract.request.deadline = Clock::now() + 1s;
        BoundExecution execution{std::move(assignment), payload::Payload(std::move(bytes)), contract.request.deadline};
        TaskStreamSourceCallbacks callbacks;
        callbacks.complete = [completed](TaskOutcome outcome) { completed->set_value(std::move(outcome)); };
        m_sourceStreams->Invoke(
            m_channel, *dcp::task::PluginExecutionService::descriptor()->FindMethodByName("ExecuteTask"),
            std::move(execution), std::move(contract), std::move(callbacks)
        );
        return result;
    }
    std::filesystem::path m_directory;
    std::shared_ptr<TaskStream> m_streams;
    std::shared_ptr<TaskStream> m_sourceStreams;
    std::unique_ptr<DirectDeliveryNode> m_node;
    std::shared_ptr<TaskInvocationClient> m_client;
    std::shared_ptr<PluginShutdown> m_shutdown;
    std::shared_ptr<std::atomic<int>> m_calls;
    std::shared_ptr<ExecutionGate> m_gate;
    std::string m_instance;
    PluginAdvertisement m_descriptor;
    std::unique_ptr<PluginRuntime> m_runtime;
    std::unique_ptr<PluginTaskDelivery> m_delivery;
    std::unique_ptr<PluginRuntimeRpc> m_rpc;
    brpc::Server m_server;
    std::shared_ptr<brpc::Channel> m_channel;
};

TEST_F(PluginTaskDeliveryTest, ReceivesCompleteLargeBodyAuthorizesOnceAndReportsOwnedResult)
{
    const std::string bytes(payload::kChunkBytes + 19, 's');
    Publish(bytes);
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    auto outcome = result.get();
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    auto& success = std::get<TaskSuccess>(outcome.value);
    // 完整接收后立即消费且没有预算压力，热结果可以直接留在内存。
    EXPECT_TRUE(success.result.IsMemory());
    auto received = std::move(success.result).TakeBytes(bytes.size());
    ASSERT_TRUE(std::holds_alternative<std::string>(received));
    EXPECT_EQ(std::get<std::string>(received), bytes);
    ASSERT_TRUE(m_node->Wait([&] { return m_node->reports.load() == 1; }));
    EXPECT_EQ(m_calls->load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
    EXPECT_EQ(m_node->connections.load(), 1);
}

TEST_F(PluginTaskDeliveryTest, EmptyAndEmbeddedNullInputsKeepExactBytes)
{
    for (const auto& bytes : {std::string{}, std::string("A\0\xffZ", 4)}) {
        m_node->result = std::make_shared<std::promise<TaskOutcome>>();
        auto result = m_node->result->get_future();
        Publish(bytes);
        if (!m_delivery) {
            Start();
        }
        ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
        auto outcome = result.get();
        ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
        auto& success = std::get<TaskSuccess>(outcome.value);
        EXPECT_EQ(success.resultEncoding, PayloadEncoding::kProtobuf);
        EXPECT_EQ(success.receipt.pluginInstanceId, m_instance);
        auto actual = std::move(success.result).TakeBytes(bytes.size());
        ASSERT_TRUE(std::holds_alternative<std::string>(actual));
        EXPECT_EQ(std::get<std::string>(actual), bytes);
        ASSERT_TRUE(m_node->Wait([&] { return m_delivery->Snapshot().liveTransfers == 0; }));
    }
    EXPECT_EQ(m_calls->load(), 2);
    EXPECT_EQ(m_node->authorizations.load(), 2);
}

TEST_F(PluginTaskDeliveryTest, LostReportConfirmationQueriesOriginalTaskWithoutReexecuting)
{
    m_node->dropFirstReport = true;
    m_node->applyDroppedReport = true;
    Publish("lost-report");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    ASSERT_TRUE(result.get().IsSucceeded());
    ASSERT_TRUE(m_node->Wait([&] { return m_node->queries.load() >= 1; }));
    EXPECT_EQ(m_calls->load(), 1);
    EXPECT_EQ(m_node->reports.load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
}

TEST_F(PluginTaskDeliveryTest, SlowFailedConfirmationsCannotStarveLaterTasks)
{
    ConfirmationNode confirmations;
    brpc::Server confirmationServer;
    ASSERT_EQ(confirmationServer.AddService(&confirmations, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(confirmationServer.Start("127.0.0.1:0", nullptr), 0);
    test::ScopeExit cleanup([&] {
        confirmations.Finish();
        if (m_delivery) {
            m_delivery->CloseAdmission();
            test::RequireTestDrain(m_delivery->WaitDrained(2s), "公平确认测试交付尾部");
        }
        confirmationServer.Stop(0);
        confirmationServer.Join();
    });
    ConfigureRuntime(4 * payload::kChunkBytes, [](const auto&, auto&) {
        return std::optional<execution_contract::ExecutionOutcome>{};
    });
    const auto endpoint = "127.0.0.1:" + std::to_string(confirmationServer.listen_address().port);
    Start(3, endpoint);
    const std::vector<std::string> taskIds{
        "00000000-0000-4000-8000-000000000001", "00000000-0000-4000-8000-000000000002",
        "00000000-0000-4000-8000-000000000003"
    };
    confirmations.successfulTask = taskIds.back();
    for (const auto& taskId : taskIds) {
        execution_contract::ExecutionAssignment assignment;
        assignment.selection = {m_descriptor.contract.release, "echo.copy"};
        assignment.binding = {taskId, taskId, GenerateUuidV4(), m_node->instanceId, m_instance};
        assignment.requestId = GenerateUuidV4();
        assignment.selectedOutputEncoding = m_descriptor.contract.operations.front().outputEncoding;
        auto result = Attempt(std::move(assignment), "body");
        ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
        EXPECT_TRUE(result.get().IsSucceeded());
        ASSERT_TRUE(m_node->Wait([&] { return m_runtime->Snapshot().admission.sessions == 0; }));
    }
    ASSERT_TRUE(confirmations.WaitAttempts(1));
    ASSERT_TRUE(m_streams->WaitDrained(2s));
    ASSERT_EQ(m_delivery->Snapshot().pendingConfirmations, 3U);
    confirmations.Release();
    ASSERT_TRUE(confirmations.WaitAttempts(4));
    const auto attempts = confirmations.Attempts();
    EXPECT_EQ(std::vector<std::string>(attempts.begin(), attempts.begin() + 3), taskIds);
    confirmations.Finish();
    ASSERT_TRUE(m_node->Wait([&] { return m_delivery->Snapshot().liveTransfers == 0; }));
    EXPECT_EQ(m_calls->load(), 3);
}

TEST_F(PluginTaskDeliveryTest, NewConfirmationsDoNotDisplaceAnOlderDueRetry)
{
    ConfirmationNode confirmations;
    brpc::Server confirmationServer;
    ASSERT_EQ(confirmationServer.AddService(&confirmations, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(confirmationServer.Start("127.0.0.1:0", nullptr), 0);
    test::ScopeExit cleanup([&] {
        confirmations.Finish();
        if (m_delivery) {
            m_delivery->CloseAdmission();
            test::RequireTestDrain(m_delivery->WaitDrained(2s), "新旧确认公平测试交付尾部");
        }
        confirmationServer.Stop(0);
        confirmationServer.Join();
    });
    ConfigureRuntime(4 * payload::kChunkBytes, [](const auto&, auto&) {
        return std::optional<execution_contract::ExecutionOutcome>{};
    });
    const auto endpoint = "127.0.0.1:" + std::to_string(confirmationServer.listen_address().port);
    Start(3, endpoint);
    const std::vector<std::string> taskIds{
        "00000000-0000-4000-8000-000000000001", "00000000-0000-4000-8000-000000000002",
        "00000000-0000-4000-8000-000000000003"
    };
    confirmations.Hold(taskIds[1]);
    for (const auto& taskId : taskIds) {
        if (taskId == taskIds.back()) {
            ASSERT_TRUE(m_streams->WaitDrained(2s));
            confirmations.Release();
            ASSERT_TRUE(confirmations.WaitAttempts(2));
            // 第二项已开始，证明第一项失败后的 retryAt 已写回；等其 10ms 退避到期再接纳新项。
            std::this_thread::sleep_for(20ms);
        }
        execution_contract::ExecutionAssignment assignment;
        assignment.selection = {m_descriptor.contract.release, "echo.copy"};
        assignment.binding = {taskId, taskId, GenerateUuidV4(), m_node->instanceId, m_instance};
        assignment.requestId = GenerateUuidV4();
        assignment.selectedOutputEncoding = m_descriptor.contract.operations.front().outputEncoding;
        auto result = Attempt(std::move(assignment), "body");
        ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
        EXPECT_TRUE(result.get().IsSucceeded());
        ASSERT_TRUE(m_node->Wait([&] { return m_runtime->Snapshot().admission.sessions == 0; }));
    }
    ASSERT_TRUE(m_streams->WaitDrained(2s));
    confirmations.ReleaseHeld();
    ASSERT_TRUE(confirmations.WaitAttempts(3));
    const auto attempts = confirmations.Attempts();
    const std::vector<std::string> expected{taskIds[0], taskIds[1], taskIds[0]};
    EXPECT_EQ(std::vector<std::string>(attempts.begin(), attempts.begin() + 3), expected);
    confirmations.Finish();
    ASSERT_TRUE(m_node->Wait([&] { return m_delivery->Snapshot().liveTransfers == 0; }));
    EXPECT_EQ(m_calls->load(), 3);
}

TEST_F(PluginTaskDeliveryTest, LostAuthorizationReplyQueriesOriginalGrantWithoutAuthorizingAgain)
{
    m_node->dropFirstAuthorization = true;
    Publish("original-authorization");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    auto outcome = result.get();
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_GE(m_node->queries.load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
    EXPECT_EQ(m_calls->load(), 1);
}

TEST_F(PluginTaskDeliveryTest, UnconfirmedReportKeepsBoundedSlotAndRejectsAnotherTask)
{
    m_node->rejectReports = true;
    auto metadata = Publish("opaque");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    ASSERT_TRUE(result.get().IsSucceeded());
    ASSERT_TRUE(m_node->Wait([&] { return m_node->queries.load() >= 1; }));
    EXPECT_EQ(m_delivery->Snapshot().liveTransfers, 1U);
    metadata.binding.taskId = GenerateUuidV4();
    metadata.binding.rootTaskId = metadata.binding.taskId;
    metadata.requestId = GenerateUuidV4();
    metadata.selectedOutputEncoding = m_descriptor.contract.operations.front().outputEncoding;
    auto rejected = Attempt(metadata, "opaque");
    ASSERT_EQ(rejected.wait_for(3s), std::future_status::ready);
    const auto failure = rejected.get();
    EXPECT_EQ(failure.Code(), ExecutionCode::kUnavailable);
    EXPECT_TRUE(failure.WasNotStarted());
    m_node->rejectReports = false;
    ASSERT_TRUE(m_node->Wait([&] { return m_delivery->Snapshot().liveTransfers == 0; }));
    EXPECT_GE(m_node->reports.load(), 2);
    EXPECT_EQ(m_calls->load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
}

TEST_F(PluginTaskDeliveryTest, QueryErrorKeepsConfirmationRecordWithoutReexecutingOrReporting)
{
    m_node->dropFirstReport = true;
    m_node->queryError = true;
    Publish("query-error");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    ASSERT_TRUE(result.get().IsSucceeded());
    ASSERT_TRUE(m_node->Wait([&] { return m_node->queries.load() >= 2; }));
    EXPECT_EQ(m_delivery->Snapshot().liveTransfers, 1U);
    EXPECT_EQ(m_node->reports.load(), 1);
    EXPECT_EQ(m_calls->load(), 1);
    m_node->queryError = false;
    ASSERT_TRUE(m_node->Wait([&] { return m_delivery->Snapshot().liveTransfers == 0; }));
    EXPECT_EQ(m_calls->load(), 1);
}

TEST_F(PluginTaskDeliveryTest, LostAuthorizationAndQueryErrorCannotExecuteOrAuthorizeAgain)
{
    m_node->dropFirstAuthorization = true;
    m_node->queryError = true;
    Publish("query-denied");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kInstanceMismatch);
    EXPECT_EQ(m_calls->load(), 0);
    EXPECT_EQ(m_node->authorizations.load(), 1);
    m_node->queryError = false;
    ASSERT_TRUE(m_node->Wait([&] { return m_delivery->Snapshot().liveTransfers == 0; }));
}

TEST_F(PluginTaskDeliveryTest, ResultConfirmationSurvivesCalculationDeadlineWithoutReexecution)
{
    m_node->rejectReports = true;
    Publish("complete-before-deadline", 300);
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    ASSERT_TRUE(result.get().IsSucceeded());
    ASSERT_TRUE(m_node->Wait([&] { return m_node->reports.load() >= 1; }));
    const auto afterCalculationDeadline = Clock::now() + 350ms;
    ASSERT_TRUE(m_node->Wait([&] { return Clock::now() >= afterCalculationDeadline; }));
    EXPECT_EQ(m_delivery->Snapshot().liveTransfers, 1U);
    m_node->rejectReports = false;
    ASSERT_TRUE(m_node->Wait([&] { return m_delivery->Snapshot().liveTransfers == 0; }));
    EXPECT_EQ(m_calls->load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
}

TEST_F(PluginTaskDeliveryTest, ClosingTheNodeWaitsItsOwnAcknowledgementTailAndKeepsSharedStreamsOpen)
{
    auto received = std::make_shared<std::promise<void>>();
    auto accepting = received->get_future();
    std::promise<void> release;
    auto allowed = release.get_future().share();
    bool wasReleased = false;
    test::ScopeExit cleanup([&] {
        if (!wasReleased) {
            release.set_value();
        }
        m_node->Close();
        test::RequireTestDrain(m_node->WaitDrained(3s), "关闭节点后的ACK捕获");
    });
    m_node->beforeResultAcknowledgement = [received, allowed](const TaskReport&) {
        received->set_value();
        allowed.wait();
    };
    Publish("ack-tail");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(accepting.wait_for(2s), std::future_status::ready);
    // 来源主动离线后不再提供元数据确认；为插件保留独立、有界的确认清理期限。
    m_shutdown->Request(1s);
    m_node->Close();
    EXPECT_FALSE(m_node->WaitDrained(10ms));
    // 节点只能取消自己的会话；其它使用者仍可在同一 TaskStream 创建流。
    brpc::Controller independentController;
    TaskStreamContract contract;
    contract.request = {GenerateUuidV4(), 0, 1, 1, Clock::now() + 1s};
    contract.selection = {m_descriptor.contract.release, "echo.copy"};
    contract.inputEncoding = PayloadEncoding::kProtobuf;
    contract.outputEncoding = PayloadEncoding::kProtobuf;
    contract.pluginInstanceId = m_instance;
    TaskStreamSourceCallbacks callbacks;
    callbacks.complete = [](TaskOutcome) {};
    auto independent = test::TaskStreamTestPeer::CreateSource(
        *m_sourceStreams, independentController, contract, payload::Payload(""), std::move(callbacks)
    );
    ASSERT_TRUE(independent);
    independent->Cancel();
    independent.reset();
    wasReleased = true;
    release.set_value();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_TRUE(m_node->WaitDrained(2s));
    EXPECT_TRUE(m_sourceStreams->WaitDrained(2s));
}

TEST_F(PluginTaskDeliveryTest, ReceivedSuccessSurvivesLostAcknowledgementAndTransportFailure)
{
    std::promise<void> received;
    auto accepting = received.get_future();
    std::promise<void> release;
    auto allowed = release.get_future().share();
    struct ReleaseOnExit
    {
        std::promise<void>& release;
        bool completed = false;
        void Complete()
        {
            if (!completed) {
                completed = true;
                release.set_value();
            }
        }
        ~ReleaseOnExit() { Complete(); }
    } releaseOnExit{release};
    m_node->beforeResultAcknowledgement = [&received, allowed](const TaskReport& report) {
        EXPECT_TRUE(report.IsSucceeded());
        received.set_value();
        allowed.wait();
    };
    Publish("success-before-ack", 300);
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(accepting.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(m_streams->WaitDrained(2s));
    ASSERT_TRUE(m_node->Wait([&] { return m_delivery->Snapshot().liveTransfers == 0; }));
    EXPECT_GE(m_node->queries.load(), 1);
    EXPECT_EQ(m_node->mismatchedReports.load(), 0);
    const auto confirmed = m_node->ConfirmedReport();
    if (!confirmed) {
        FAIL() << "已接管成功的报告尚未确认";
        return;
    }
    EXPECT_TRUE(confirmed->IsSucceeded());
    releaseOnExit.Complete();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_TRUE(m_sourceStreams->WaitDrained(2s));
    EXPECT_EQ(m_calls->load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
}

TEST_F(PluginTaskDeliveryTest, RejectedOriginalSuccessConfirmsTheReceivedSendingFailure)
{
    storage::FileStoreOptions files;
    files.directory = m_directory / "small-outgoing";
    files.minFreeSize = 0;
    TaskStreamOptions options;
    options.files = std::make_shared<storage::FileStore>(files);
    options.maxOutgoingSize = 1;
    m_streams = std::make_shared<TaskStream>(std::move(options));
    Publish("unsent-success");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kInternal);
    ASSERT_TRUE(m_node->Wait([&] { return m_delivery->Snapshot().liveTransfers == 0; }));
    EXPECT_EQ(m_node->mismatchedReports.load(), 1);
    EXPECT_EQ(m_node->reports.load(), 2);
    const auto confirmed = m_node->ConfirmedReport();
    if (!confirmed) {
        FAIL() << "已接管发送失败的报告尚未确认";
        return;
    }
    EXPECT_EQ(confirmed->Code(), ExecutionCode::kInternal);
    EXPECT_EQ(m_calls->load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
}

TEST_F(PluginTaskDeliveryTest, StopRejectsNewTaskBeforeInputOrAuthorization)
{
    Start();
    m_delivery->CloseAdmission();
    Publish("closed");
    auto result = m_node->result->get_future();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kStopping);
    EXPECT_TRUE(outcome.WasNotStarted());
    EXPECT_TRUE(m_delivery->WaitDrained(500ms));
    EXPECT_EQ(m_calls->load(), 0);
    EXPECT_EQ(m_node->authorizations.load(), 0);
}

TEST_F(PluginTaskDeliveryTest, OrdinaryRpcWithoutBodyStreamCannotReserveOrExecuteTask)
{
    Start();
    execution_contract::ExecutionAssignment assignment;
    assignment.selection = {m_descriptor.contract.release, "echo.copy"};
    const auto taskId = GenerateUuidV4();
    assignment.binding = {taskId, taskId, GenerateUuidV4(), m_node->instanceId, m_instance};
    assignment.requestId = GenerateUuidV4();
    assignment.selectedOutputEncoding = m_descriptor.contract.operations.front().outputEncoding;
    dcp::task::TaskAssignment request;
    protocol::WriteAssignment(assignment, Clock::now() + 1s, &request);
    dcp::task::BoundTaskResponse response;
    brpc::Controller controller;
    dcp::task::PluginExecutionService_Stub stub(m_channel.get());
    stub.ExecuteTask(&controller, &request, &response, nullptr);
    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    ASSERT_TRUE(response.has_error());
    EXPECT_EQ(response.error().code(), dcp::execution::ExecutionError::INVALID_ARGUMENT);
    EXPECT_EQ(response.error().fact(), dcp::execution::ExecutionError::NOT_STARTED);
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 0U);
    EXPECT_EQ(m_delivery->Snapshot().liveTransfers, 0U);
    EXPECT_EQ(m_calls->load(), 0);
    EXPECT_EQ(m_node->authorizations.load(), 0);
}

TEST_F(PluginTaskDeliveryTest, RejectsWrongInstanceBeforeInputOrAuthorization)
{
    m_node->wrongPluginInstance = true;
    Publish("opaque");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(outcome.WasNotStarted());
    EXPECT_EQ(m_calls->load(), 0);
    EXPECT_EQ(m_node->authorizations.load(), 0);
    EXPECT_EQ(m_streams->Snapshot().receivers, 0U);
}

TEST_F(PluginTaskDeliveryTest, RejectsDifferentReleaseBeforeBodyOrAuthorization)
{
    auto metadata = Publish("opaque");
    metadata.selection.release.version += "+other";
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
    EXPECT_EQ(m_node->reports.load(), 0);
}

TEST_F(PluginTaskDeliveryTest, DuplicateTaskCannotBeAcceptedWhileItsExecutionIsRunning)
{
    m_gate->blocked = true;
    const auto metadata = Publish("opaque");
    auto result = m_node->result->get_future();
    Start(2);
    ASSERT_TRUE(m_node->Wait([&] { return m_calls->load() == 1; }));
    auto duplicate = Attempt(metadata, "opaque");
    ASSERT_EQ(duplicate.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(duplicate.get().Code(), ExecutionCode::kNotDispatched);
    {
        std::lock_guard<std::mutex> lock(m_gate->mutex);
        m_gate->blocked = false;
        m_gate->changed.notify_all();
    }
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(m_calls->load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
}

TEST_F(PluginTaskDeliveryTest, FailedStreamAttachmentReturnsDeliverySlotAndPreservesExecutionDeduplication)
{
    storage::FileStoreOptions files;
    files.directory = m_directory / "limited-sessions";
    files.minFreeSize = 0;
    TaskStreamOptions options{std::make_shared<storage::FileStore>(files)};
    options.maxSessions = 1;
    m_streams = std::make_shared<TaskStream>(std::move(options));

    m_gate->blocked = true;
    auto rejectedAssignment = Publish("running");
    auto running = m_node->result->get_future();
    Start(2);
    ASSERT_TRUE(m_node->Wait([&] { return m_calls->load() == 1; }));

    rejectedAssignment.binding.taskId = GenerateUuidV4();
    rejectedAssignment.binding.rootTaskId = rejectedAssignment.binding.taskId;
    rejectedAssignment.requestId = GenerateUuidV4();
    // 交付还有空槽，但共享流容量已满；建流失败先同步通知关闭，再返回接纳方。
    auto rejected = Attempt(rejectedAssignment, "rejected");
    ASSERT_EQ(rejected.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(rejected.get().Code(), ExecutionCode::kTransportFailure);
    EXPECT_EQ(m_delivery->Snapshot().liveTransfers, 1U);
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 1U);
    EXPECT_EQ(m_node->authorizations.load(), 1);

    {
        std::lock_guard<std::mutex> lock(m_gate->mutex);
        m_gate->blocked = false;
        m_gate->changed.notify_all();
    }
    ASSERT_EQ(running.wait_for(3s), std::future_status::ready);
    ASSERT_TRUE(running.get().IsSucceeded());
    ASSERT_TRUE(m_node->Wait([&] { return m_delivery->Snapshot().liveTransfers == 0; }));
    ASSERT_TRUE(m_streams->WaitDrained(2s));

    auto duplicate = Attempt(rejectedAssignment, "rejected");
    ASSERT_EQ(duplicate.wait_for(3s), std::future_status::ready);
    const auto duplicateOutcome = duplicate.get();
    EXPECT_EQ(duplicateOutcome.Code(), ExecutionCode::kNotDispatched);
    EXPECT_EQ(duplicateOutcome.message, "执行记录容量不足或任务重复");
    EXPECT_TRUE(duplicateOutcome.WasNotStarted());
    EXPECT_EQ(m_delivery->Snapshot().liveTransfers, 0U);
    EXPECT_EQ(m_node->authorizations.load(), 1);
    ASSERT_TRUE(m_streams->WaitDrained(2s));
}

TEST_F(PluginTaskDeliveryTest, AuthorizationDenialNeverManufacturesSuccess)
{
    m_node->denyAuthorization = true;
    Publish("opaque");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_FALSE(outcome.IsSucceeded());
    EXPECT_TRUE(outcome.WasNotStarted());
    EXPECT_EQ(m_calls->load(), 0);
    EXPECT_EQ(m_node->authorizations.load(), 1);
}

TEST_F(PluginTaskDeliveryTest, ActualResultBeyondFixedOperationLimitIsDeliveredAsFailure)
{
    ConfigureRuntime(5);
    Publish("opaque");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(m_calls->load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
}

TEST_F(PluginTaskDeliveryTest, DeadlineClosesCommunicationButKeepsNonCooperativeExecutionAlive)
{
    m_gate->blocked = true;
    Publish("opaque", 100);
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_EQ(m_runtime->Snapshot().execution.running, 1U);
    EXPECT_GT(m_runtime->Snapshot().admission.sessions, 0U);
    EXPECT_TRUE(m_streams->WaitDrained(2s));
    EXPECT_EQ(m_runtime->Snapshot().execution.running, 1U);
    EXPECT_GT(m_runtime->Snapshot().admission.sessions, 0U);
    {
        std::lock_guard<std::mutex> lock(m_gate->mutex);
        m_gate->blocked = false;
        m_gate->changed.notify_all();
    }
}

TEST_F(PluginTaskDeliveryTest, AlgorithmExceptionBecomesFailureWithOneExecutionAndAuthorization)
{
    m_gate->throwOnExecution = true;
    Publish("opaque");
    auto result = m_node->result->get_future();
    Start();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(m_calls->load(), 1);
    EXPECT_EQ(m_node->authorizations.load(), 1);
}

TEST_F(PluginTaskDeliveryTest, OptionalAuthorizationQueryBindingMustMatchTheExplicitDescriptorContract)
{
    auto binding = BindPluginTaskRpc();
    binding.queryTaskDelivery = binding.claimExecution;
    EXPECT_THROW(TaskInvocationClient(m_node->Endpoint(), binding, m_instance), std::invalid_argument);
    binding = BindPluginTaskRpc();
    binding.queryTaskDelivery = nullptr;
    EXPECT_NO_THROW(TaskInvocationClient(m_node->Endpoint(), binding, m_instance));
}
}  // namespace
}  // namespace dcp::plugin

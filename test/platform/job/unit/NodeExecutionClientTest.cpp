/** @brief 控制端到节点的 v12 正式发布客户端与流所有权测试。 */
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/errno.pb.h>
#include <brpc/server.h>
#include <bthread/bthread.h>
#include <gtest/gtest.h>

#include "job/NodeExecutionClient.h"
#include "node_execution_v12.pb.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginCapabilitiesTestSupport.h"
#include "support/ScopeExit.h"
#include "support/WorkerTaskTestServer.h"
#include "task_lifecycle.pb.h"
#include "transport/TaskExecution.h"

namespace dcp {
using dcp::execution_contract::ExecutionFailure;
using dcp::execution_contract::ExecutionSuccess;

/** @brief 在缓存边界控制交错，不向生产调用暴露淘汰接口 */
class NodeExecutionClientTestPeer
{
public:
    static auto Acquire(NodeExecutionClient& client, const NodeDispatchTarget& target)
    {
        return client.GetChannel(target);
    }

    static void Evict(
        NodeExecutionClient& client, const NodeDispatchTarget& target, const std::shared_ptr<brpc::Channel>& entry
    )
    {
        client.RemoveChannel(client.m_impl, target, entry);
    }
};

namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
using namespace std::chrono_literals;

/** @brief 只注入已接纳发布的应答故障和原任务查询，不模拟调度或计算队列。 */
class PublicationConfirmationService final : public node::v12::NodeExecutionService,
                                             public execution::v12::ExecutionControlService
{
public:
    explicit PublicationConfirmationService(
        std::shared_ptr<storage::FileStore> files, PluginDefinition definition = test::TestDescriptor()
    )
        : m_definition(std::move(definition))
        , m_streams(TaskStreamOptions{std::move(files)})
    {
        if (m_server.AddService(static_cast<node::v12::NodeExecutionService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) !=
                0 ||
            m_server.AddService(
                static_cast<execution::v12::ExecutionControlService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
            ) != 0 ||
            m_server.Start("127.0.0.1:0", nullptr) != 0) {
            throw std::runtime_error("发布确认测试服务启动失败");
        }
    }
    ~PublicationConfirmationService() override
    {
        m_streams.Close();
        m_server.Stop(0);
        m_server.Join();
        test::RequireTestDrain(m_streams.WaitDrained(2s), "发布确认替身流回调");
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }
    void PublishTask(
        google::protobuf::RpcController* raw, const task::v12::TaskAssignment* request,
        task::v12::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++publications;
        std::string error;
        auto metadata = protocol::v12::ReadAssignment(*request, error);
        if (!metadata) {
            raw->SetFailed(error);
            return;
        }
        publishedTaskId = metadata->binding.taskId;
        TaskStreamContract contract;
        contract.request.requestId = metadata->requestId;
        contract.selection = metadata->selection;

        contract.inputEncoding = PayloadEncoding::kProtobuf;
        contract.outputEncoding = PayloadEncoding::kProtobuf;
        contract.pluginInstanceId = metadata->binding.pluginInstanceId;
        contract.request.inputSize =
            TaskStream::ReadInputSize(*static_cast<brpc::Controller*>(raw), m_definition.limits.maxInputSize, error);
        if (!contract.request.inputSize) {
            raw->SetFailed(error);
            return;
        }
        contract.request.maxInputSize = m_definition.limits.maxInputSize;
        contract.request.maxResultSize = m_definition.limits.maxResultSize;
        contract.request.deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(request->remaining_timeout());
        TaskStreamExecutorCallbacks callbacks;
        callbacks.execute = [this](TaskRequest, const TaskDone& complete) {
            ++executions;
            complete(TaskOutcome::Failed(ExecutionCode::kInternal, "应答不确定时不应发送输入"));
        };
        auto session =
            m_streams.Accept(*static_cast<brpc::Controller*>(raw), std::move(contract), std::move(callbacks));
        EXPECT_TRUE(session);

        if (session && !invalidPublicationResponse) {
            response->set_remaining_timeout(request->remaining_timeout());
        }
        if (!invalidPublicationResponse) {
            static_cast<brpc::Controller*>(raw)->SetFailed(brpc::EEOF, "发布已接纳后丢失应答");
        }
    }
    void QueryExecutionState(
        google::protobuf::RpcController*, const execution::v12::QueryExecutionStateRequest* request,
        execution::v12::ExecutionStateResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++queries;
        queriedTaskId = request->task_id();
        queriedNodeId = request->expected_instance_id();
        if (queryDelay > 0) {
            bthread_usleep(static_cast<long long>(queryDelay) * 1000);
        }
        if (queryRelease.valid()) {
            queryEntered.set_value();
            queryRelease.wait();
        }

        if (invalidQueryResponse) {
            return;
        }
        if (known) {
            protocol::v12::WriteExecutionState(
                {wrongTask ? GenerateUuidV4() : publishedTaskId, phase, ExecutionCode::kNotDispatched, {}, {}},
                response->mutable_state()
            );
        } else {
            response->set_unknown(true);
        }
    }

    bool known = true;
    bool wrongTask = false;
    bool invalidQueryResponse = false;
    bool invalidPublicationResponse = false;
    int queryDelay = 0;
    execution_contract::ExecutionPhase phase = execution_contract::ExecutionPhase::kDrained;
    std::atomic<int> publications{0};
    std::atomic<int> queries{0};
    std::atomic<int> executions{0};
    std::string publishedTaskId;
    std::string queriedTaskId;
    std::string queriedNodeId;
    std::promise<void> queryEntered;
    std::shared_future<void> queryRelease;

private:
    PluginDefinition m_definition;
    TaskStream m_streams;
    brpc::Server m_server;
};

class NodeExecutionClientTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(m_server.Start());
        m_directory = std::filesystem::temp_directory_path() / ("dcp-node-client-" + GenerateUuidV4());
        storage::FileStoreOptions options;
        options.directory = m_directory;
        options.minFreeSize = 0;
        m_files = std::make_shared<storage::FileStore>(options);
        m_streams = std::make_unique<TaskStream>(TaskStreamOptions{m_files});
    }
    void TearDown() override
    {
        if (m_streams) {
            m_streams->Close();
            test::RequireTestDrain(m_streams->WaitDrained(2s), "节点客户端测试流回调");
        }
        m_server.Stop();
        m_streams.reset();
        m_files.reset();
        std::filesystem::remove_all(m_directory);
    }
    NodeDispatchTarget Target() const
    {
        return {
            m_server.Endpoint(), m_server.instanceId, m_server.descriptor, m_server.instanceId,
            test::EnabledCapabilities(m_server.descriptor)
        };
    }
    std::future<ExecutionOutcome> Start(NodeExecutionClient& client, std::string data = "{}")
    {
        auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
        auto future = promise->get_future();
        Publish(
            client, Target(), test::TestInvocation(std::move(data)), std::chrono::steady_clock::now() + 2s,
            [promise](ExecutionOutcome outcome) { promise->set_value(std::move(outcome)); }
        );
        return future;
    }
    void Publish(
        NodeExecutionClient& client, const NodeDispatchTarget& target, dcp::BoundExecution invocation,
        std::chrono::steady_clock::time_point deadline, execution_contract::ExecutionDone done
    )
    {
        invocation.assignment.binding = {
            m_server.instanceId, m_server.instanceId, m_server.instanceId, m_server.instanceId, target.pluginInstanceId
        };
        invocation.deadline = deadline;
        client.ExecuteTaskAsync(
            target, std::move(invocation), *m_streams, {},
            [done = std::move(done)](TaskOutcome outcome) mutable {
                if (auto* success = std::get_if<TaskSuccess>(&outcome.value)) {
                    auto bytes = std::move(success->result).TakeBytes(64 * 1024 * 1024);
                    if (const auto* failure = std::get_if<storage::FileFailure>(&bytes)) {
                        done(ExecutionOutcome::Failed(ExecutionCode::kInternal, failure->message));
                        return;
                    }
                    done(ExecutionOutcome::Succeeded(
                        success->resultEncoding, std::get<std::string>(std::move(bytes)), std::move(outcome.message),
                        std::move(success->receipt)
                    ));
                } else {
                    done({std::get<ExecutionFailure>(std::move(outcome.value)), std::move(outcome.message)});
                }
            }
        );
    }
    std::filesystem::path m_directory;
    std::shared_ptr<storage::FileStore> m_files;
    std::unique_ptr<TaskStream> m_streams;
    test::WorkerTaskTestServer m_server;
};
TEST_F(NodeExecutionClientTest, EvictionPreservesBorrowedChannelAndLateFailureCannotEvictReplacement)
{
    NodeExecutionClient client;
    auto old = NodeExecutionClientTestPeer::Acquire(client, Target());
    ASSERT_NE(old, nullptr);
    std::weak_ptr<void> lifetime = old;
    NodeExecutionClientTestPeer::Evict(client, Target(), old);
    EXPECT_FALSE(lifetime.expired());
    auto replacement = NodeExecutionClientTestPeer::Acquire(client, Target());
    ASSERT_NE(old, replacement);
    NodeExecutionClientTestPeer::Evict(client, Target(), old);
    EXPECT_EQ(replacement, NodeExecutionClientTestPeer::Acquire(client, Target()));
    node::v12::NodeExecutionService_Stub stub(old.get());
    node::v12::WorkerProbeRequest request;

    node::v12::WorkerProbeResponse response;
    brpc::Controller controller;
    controller.set_max_retry(0);
    stub.WorkerProbe(&controller, &request, &response, nullptr);
    EXPECT_FALSE(controller.Failed());
    EXPECT_EQ(response.instance_id(), m_server.instanceId);
    old.reset();
    EXPECT_TRUE(lifetime.expired());
}
TEST_F(NodeExecutionClientTest, BinaryInputAndStructuredAlgorithmFailureRemainSeparate)
{
    NodeExecutionClient client;
    const std::string bytes("a\0z", 3);
    const auto success = Start(client, bytes).get();
    EXPECT_TRUE(success.IsSucceeded());
    EXPECT_EQ(std::get<ExecutionSuccess>(success.value).resultData, bytes);
    EXPECT_EQ(std::get<ExecutionSuccess>(success.value).resultEncoding, PayloadEncoding::kProtobuf);
    m_server.code = ExecutionCode::kExecutionFailed;
    m_server.diagnostics = "原算法诊断";
    m_server.externalCode = 17;
    const auto failure = Start(client).get();
    EXPECT_EQ(failure.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_FALSE(failure.IsSucceeded());
    EXPECT_EQ(std::get<ExecutionFailure>(failure.value).diagnostics, "原算法诊断");
    EXPECT_EQ(std::get<ExecutionFailure>(failure.value).externalCode, 17);
}

TEST_F(NodeExecutionClientTest, AnotherValidPluginReceiptCannotSatisfyPinnedDestination)
{
    NodeExecutionClient client;
    auto target = Target();
    target.pluginInstanceId = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa";
    std::promise<ExecutionOutcome> completion;
    auto result = completion.get_future();
    Publish(
        client, target, test::TestInvocation(), std::chrono::steady_clock::now() + 2s,
        [&completion](ExecutionOutcome outcome) { completion.set_value(std::move(outcome)); }
    );
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTransportFailure);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_EQ(m_server.calls.load(), 1);
}

TEST_F(NodeExecutionClientTest, MismatchedNodeBindingIsRejectedBeforeOpeningRpc)
{
    NodeExecutionClient client;
    auto invocation = test::TestInvocation();
    const auto taskId = GenerateUuidV4();
    invocation.assignment.binding = {taskId, taskId, GenerateUuidV4(), m_server.instanceId, m_server.instanceId};
    invocation.deadline = std::chrono::steady_clock::now() + 1s;
    auto target = Target();
    target.nodeInstanceId = GenerateUuidV4();
    std::promise<TaskOutcome> completion;
    auto result = completion.get_future();
    client.ExecuteTaskAsync(target, std::move(invocation), *m_streams, {}, [&completion](TaskOutcome outcome) {
        completion.set_value(std::move(outcome));
    });
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    const auto refused = result.get();
    EXPECT_EQ(refused.Code(), ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(refused.WasNotStarted());
    EXPECT_FALSE(refused.ExecutionMayContinue());
    EXPECT_EQ(m_server.calls.load(), 0);
    EXPECT_EQ(client.ChannelCount(), 0U);
}

TEST_F(NodeExecutionClientTest, MismatchedPinnedPluginBindingIsRejectedBeforeOpeningRpc)
{
    NodeExecutionClient client;
    auto invocation = test::TestInvocation();
    const auto taskId = GenerateUuidV4();
    invocation.assignment.binding = {taskId, taskId, GenerateUuidV4(), m_server.instanceId, m_server.instanceId};
    invocation.deadline = std::chrono::steady_clock::now() + 1s;
    auto target = Target();
    target.pluginInstanceId = GenerateUuidV4();
    std::promise<TaskOutcome> completion;
    auto result = completion.get_future();
    client.ExecuteTaskAsync(target, std::move(invocation), *m_streams, {}, [&completion](TaskOutcome outcome) {
        completion.set_value(std::move(outcome));
    });
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    const auto refused = result.get();
    EXPECT_EQ(refused.Code(), ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(refused.WasNotStarted());
    EXPECT_FALSE(refused.ExecutionMayContinue());
    EXPECT_EQ(m_server.calls.load(), 0);
    EXPECT_EQ(client.ChannelCount(), 0U);
}

TEST_F(NodeExecutionClientTest, ThrowingEarlyRejectionCallbacksAreNotRetried)
{
    for (const auto expected :
         {ExecutionCode::kInstanceMismatch, ExecutionCode::kNotFound, ExecutionCode::kUnavailable,
          ExecutionCode::kTimeout}) {
        for (const bool standardException : {false, true}) {
            SCOPED_TRACE(static_cast<int>(expected));
            SCOPED_TRACE(standardException);
            NodeExecutionClient client;
            auto invocation = test::TestInvocation();
            const auto taskId = GenerateUuidV4();
            invocation.assignment.binding = {
                taskId, taskId, GenerateUuidV4(), m_server.instanceId, m_server.instanceId
            };
            invocation.deadline = std::chrono::steady_clock::now() + 1s;
            auto target = Target();
            switch (expected) {
                case ExecutionCode::kInstanceMismatch:
                    target.nodeInstanceId = GenerateUuidV4();
                    break;
                case ExecutionCode::kNotFound:
                    invocation.assignment.selection.operation = "missing";
                    break;
                case ExecutionCode::kUnavailable:
                    target.endpoint.clear();
                    break;
                case ExecutionCode::kTimeout:
                    invocation.deadline = std::chrono::steady_clock::now() - 1ms;
                    break;
                default:
                    FAIL() << "未覆盖的早期拒绝场景";
            }
            int notifications = 0;
            auto observed = ExecutionCode::kSucceeded;
            EXPECT_NO_THROW(client.ExecuteTaskAsync(
                target, std::move(invocation), *m_streams, {},
                [&](TaskOutcome outcome) {
                    ++notifications;
                    observed = outcome.Code();
                    EXPECT_TRUE(outcome.WasNotStarted());
                    if (standardException) {
                        throw std::runtime_error("早期拒绝通知异常");
                    }
                    throw 1;
                }
            ));
            EXPECT_EQ(notifications, 1);
            EXPECT_EQ(observed, expected);
        }
    }
    EXPECT_EQ(m_server.calls.load(), 0);
    EXPECT_TRUE(m_streams->WaitDrained(0ms));
}

TEST_F(NodeExecutionClientTest, NonStandardResultFactoryExceptionCompletesOnceAndDrainsTheRealStream)
{
    NodeExecutionClient client;
    auto invocation = test::TestInvocation();
    const auto taskId = GenerateUuidV4();
    invocation.assignment.binding = {taskId, taskId, GenerateUuidV4(), m_server.instanceId, m_server.instanceId};
    invocation.deadline = std::chrono::steady_clock::now() + 5s;
    auto factories = std::make_shared<std::atomic<int>>(0);
    auto notifications = std::make_shared<std::atomic<int>>(0);
    auto completion = std::make_shared<std::promise<TaskOutcome>>();
    auto result = completion->get_future();
    TaskPayloadReceiverFactory receiver =
        [factories](PayloadEncoding, std::size_t) -> std::variant<payload::PayloadReceiver, storage::FileFailure> {
        ++*factories;
        throw 1;
    };
    client.ExecuteTaskAsync(
        Target(), std::move(invocation), *m_streams, std::move(receiver),
        [completion, notifications](TaskOutcome outcome) {
            if (++*notifications == 1) {
                completion->set_value(std::move(outcome));
            }
        }
    );
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    const auto outcome = result.get();
    // 工厂在收到结果头时才执行；这是异步流失败，不是同步发起失败或未启动证明。
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTransportFailure);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_TRUE(m_streams->WaitDrained(2s));
    EXPECT_EQ(factories->load(), 1);
    EXPECT_EQ(notifications->load(), 1);
    EXPECT_EQ(m_server.calls.load(), 1);
}

TEST_F(NodeExecutionClientTest, EveryStructuredExecutionFailureIsPreserved)
{
    const std::array<ExecutionCode, 6> cases{ExecutionCode::kInvalidArgument, ExecutionCode::kNotFound,
                                             ExecutionCode::kUnavailable,     ExecutionCode::kExecutionFailed,
                                             ExecutionCode::kTimeout,         ExecutionCode::kInternal};
    NodeExecutionClient client;
    for (auto code : cases) {
        m_server.code = code;
        EXPECT_EQ(Start(client).get().Code(), code);
    }
}
TEST_F(NodeExecutionClientTest, CapacityAndRpcFailuresUseSingleAttemptAndCorrectCachePolicy)
{
    NodeExecutionClient client;
    for (int error : {brpc::ELIMIT, brpc::EOVERCROWDED}) {
        m_server.rpcError = error;
        const auto refused = Start(client).get();
        EXPECT_EQ(refused.Code(), ExecutionCode::kUnavailable);
        EXPECT_TRUE(refused.WasNotStarted());
        EXPECT_EQ(client.ChannelCount(), 1U);
    }
    m_server.rpcError = brpc::EINTERNAL;
    const auto internal = Start(client).get();
    EXPECT_EQ(internal.Code(), ExecutionCode::kInternal);
    EXPECT_TRUE(internal.ExecutionMayContinue());
    EXPECT_EQ(client.ChannelCount(), 1U);
    m_server.rpcError = brpc::EREQUEST;
    const auto rejected = Start(client).get();
    EXPECT_EQ(rejected.Code(), ExecutionCode::kTransportFailure);
    EXPECT_TRUE(rejected.ExecutionMayContinue());
    EXPECT_EQ(client.ChannelCount(), 0U);
    m_server.rpcError = brpc::EEOF;
    const auto failure = Start(client).get();
    EXPECT_EQ(failure.Code(), ExecutionCode::kTransportFailure);
    EXPECT_TRUE(failure.ExecutionMayContinue());
    EXPECT_EQ(client.ChannelCount(), 0U);
    EXPECT_EQ(m_server.calls.load(), 5);
}
TEST_F(NodeExecutionClientTest, TimeoutKeepsChannelAndMarksAlgorithmUncertainty)
{
    NodeExecutionClient client({100, 20});
    m_server.delay = 100;
    const auto outcome = Start(client).get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_EQ(m_server.calls.load(), 1);
    EXPECT_EQ(client.ChannelCount(), 1U);
}

TEST_F(NodeExecutionClientTest, AppliedPublicationReplyLossQueriesOriginalTaskWithoutSendingInputAgain)
{
    PublicationConfirmationService server(m_files);
    NodeExecutionClient client;
    auto target = Target();
    target.endpoint = server.Endpoint();
    auto completed = std::make_shared<std::promise<ExecutionOutcome>>();
    auto result = completed->get_future();
    Publish(
        client, target, test::TestInvocation(), std::chrono::steady_clock::now() + 2s,
        [completed](ExecutionOutcome outcome) { completed->set_value(std::move(outcome)); }
    );
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTransportFailure);
    EXPECT_FALSE(outcome.IsSucceeded());
    EXPECT_FALSE(outcome.ExecutionMayContinue());
    EXPECT_FALSE(outcome.WasNotStarted());
    EXPECT_EQ(server.queriedTaskId, server.publishedTaskId);
    EXPECT_EQ(server.queriedNodeId, target.nodeInstanceId);
    EXPECT_EQ(server.publications.load(), 1);
    EXPECT_EQ(server.queries.load(), 1);
    EXPECT_EQ(server.executions.load(), 0);
}

TEST_F(NodeExecutionClientTest, UnknownOrReturnedPublicationQueryKeepsUncertaintyWithoutRepublishing)
{
    for (const bool known : {false, true}) {
        PublicationConfirmationService server(m_files);
        server.known = known;
        server.phase = execution_contract::ExecutionPhase::kReturned;
        NodeExecutionClient client;
        auto target = Target();
        target.endpoint = server.Endpoint();
        auto completed = std::make_shared<std::promise<ExecutionOutcome>>();
        auto result = completed->get_future();
        Publish(
            client, target, test::TestInvocation(), std::chrono::steady_clock::now() + 2s,
            [completed](ExecutionOutcome outcome) { completed->set_value(std::move(outcome)); }
        );
        ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
        const auto outcome = result.get();
        EXPECT_TRUE(outcome.ExecutionMayContinue());
        EXPECT_FALSE(outcome.WasNotStarted());
        EXPECT_EQ(server.publications.load(), 1);
        EXPECT_EQ(server.queries.load(), 1);
        EXPECT_EQ(server.executions.load(), 0);
    }
}

TEST_F(NodeExecutionClientTest, InvalidPublicationReplyQueriesButWrongTaskOrProtocolCannotProveExit)
{
    for (const bool wrongTask : {false, true}) {
        PublicationConfirmationService server(m_files);
        server.invalidPublicationResponse = true;
        server.wrongTask = wrongTask;
        server.invalidQueryResponse = !wrongTask;
        NodeExecutionClient client;
        auto target = Target();
        target.endpoint = server.Endpoint();
        auto completed = std::make_shared<std::promise<ExecutionOutcome>>();
        auto result = completed->get_future();
        Publish(
            client, target, test::TestInvocation(), std::chrono::steady_clock::now() + 2s,
            [completed](ExecutionOutcome outcome) { completed->set_value(std::move(outcome)); }
        );
        ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
        const auto outcome = result.get();
        EXPECT_TRUE(outcome.ExecutionMayContinue());
        EXPECT_FALSE(outcome.WasNotStarted());
        EXPECT_EQ(server.publications.load(), 1);
        EXPECT_EQ(server.queries.load(), 1);
        EXPECT_EQ(server.executions.load(), 0);
    }
}

TEST_F(NodeExecutionClientTest, RetiredPublicationChannelLivesThroughQueryAndClientDestruction)
{
    PublicationConfirmationService server(m_files);
    std::promise<void> release;
    server.queryRelease = release.get_future().share();
    struct ReleaseOnExit
    {
        std::promise<void>& release;
        bool released = false;
        void Release()
        {
            if (!released) {
                release.set_value();
                released = true;
            }
        }
        ~ReleaseOnExit() { Release(); }
    } releasing{release};
    auto entered = server.queryEntered.get_future();
    auto client = std::make_unique<NodeExecutionClient>();
    auto target = Target();
    target.endpoint = server.Endpoint();
    std::weak_ptr<brpc::Channel> channel = NodeExecutionClientTestPeer::Acquire(*client, target);
    auto completed = std::make_shared<std::promise<ExecutionOutcome>>();
    auto result = completed->get_future();
    Publish(
        *client, target, test::TestInvocation(), std::chrono::steady_clock::now() + 2s,
        [completed](ExecutionOutcome outcome) { completed->set_value(std::move(outcome)); }
    );
    ASSERT_EQ(entered.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(client->ChannelCount(), 0U);
    EXPECT_FALSE(channel.expired());
    client.reset();
    EXPECT_FALSE(channel.expired());
    releasing.Release();
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    EXPECT_FALSE(result.get().ExecutionMayContinue());
    EXPECT_TRUE(m_streams->WaitDrained(2s));
    EXPECT_TRUE(channel.expired());
    EXPECT_EQ(server.publications.load(), 1);
    EXPECT_EQ(server.queries.load(), 1);
    EXPECT_EQ(server.executions.load(), 0);
}

TEST_F(NodeExecutionClientTest, ConfirmationQueryUsesOriginalDeadlineAndCannotTreatItsTimeoutAsExit)
{
    PublicationConfirmationService server(m_files);
    server.queryDelay = 200;
    NodeExecutionClient client({100, 20});
    auto target = Target();
    target.endpoint = server.Endpoint();
    auto completed = std::make_shared<std::promise<ExecutionOutcome>>();
    auto result = completed->get_future();
    const auto started = std::chrono::steady_clock::now();
    Publish(client, target, test::TestInvocation(), started + 50ms, [completed](ExecutionOutcome outcome) {
        completed->set_value(std::move(outcome));
    });
    ASSERT_EQ(result.wait_for(150ms), std::future_status::ready);
    EXPECT_TRUE(result.get().ExecutionMayContinue());
    EXPECT_LT(std::chrono::steady_clock::now() - started, 150ms);
    EXPECT_EQ(server.publications.load(), 1);
    EXPECT_EQ(server.queries.load(), 1);
    EXPECT_EQ(server.executions.load(), 0);
}
TEST_F(NodeExecutionClientTest, ConflictingReceiptIsRejectedAndOldRemovalCannotEvictNewInstance)
{
    NodeExecutionClient client;
    const auto original = Target();
    EXPECT_TRUE(Start(client).get().IsSucceeded());
    m_server.instanceId = test::kReplacementInstanceId;
    EXPECT_TRUE(Start(client).get().IsSucceeded());
    EXPECT_EQ(client.ChannelCount(), 2U);
    EXPECT_TRUE(client.RemoveChannel(original));
    EXPECT_FALSE(client.RemoveChannel(original));
    EXPECT_EQ(client.ChannelCount(), 1U);
    m_server.wrongRequestId = true;
    const auto malformed = Start(client).get();
    EXPECT_EQ(malformed.Code(), ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(malformed.ExecutionMayContinue());
}
TEST_F(NodeExecutionClientTest, RequestAndChannelSurviveClientDestructionAndReturnOnlyOnce)
{
    auto client = std::make_unique<NodeExecutionClient>();
    std::promise<void> release;
    m_server.release = release.get_future().share();
    auto entered = m_server.entered.get_future();
    auto result = Start(*client, std::string("owned\0input", 11));
    ASSERT_EQ(entered.wait_for(1s), std::future_status::ready);
    client.reset();
    release.set_value();
    EXPECT_EQ(std::get<ExecutionSuccess>(result.get().value).resultData, std::string("owned\0input", 11));
    EXPECT_EQ(m_server.calls.load(), 1);
}
TEST_F(NodeExecutionClientTest, InvalidTargetAndExpiredDeadlineAreRejectedBeforeSending)
{
    NodeExecutionClient client;
    auto invocation = test::TestInvocation();
    auto target = Target();
    target.descriptor.release.version += "+other";
    std::promise<ExecutionOutcome> result;
    Publish(
        client, target, dcp::test::CloneInvocation(invocation), std::chrono::steady_clock::now() + 1s,
        [&](ExecutionOutcome outcome) { result.set_value(std::move(outcome)); }
    );
    const auto refused = result.get_future().get();
    EXPECT_EQ(refused.Code(), ExecutionCode::kNotFound);
    EXPECT_TRUE(refused.WasNotStarted());
    EXPECT_EQ(m_server.calls.load(), 0);
    std::promise<ExecutionOutcome> expired;
    Publish(
        client, Target(), dcp::test::CloneInvocation(invocation), std::chrono::steady_clock::now() - 1ms,
        [&](ExecutionOutcome outcome) { expired.set_value(std::move(outcome)); }
    );
    const auto timeout = expired.get_future().get();
    EXPECT_EQ(timeout.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(timeout.WasNotStarted());
    EXPECT_EQ(m_server.calls.load(), 0);
}
TEST(NodeExecutionClientOptionsTest, RejectsInvalidTimeoutsBeforeDispatch)
{
    NodeExecutionClientOptions options;
    options.connectTimeout = 0;
    EXPECT_THROW({ NodeExecutionClient client(options); }, std::invalid_argument);
    options = {};
    options.timeout = -1;
    EXPECT_THROW({ NodeExecutionClient client(options); }, std::invalid_argument);
}

}  // namespace
}  // namespace dcp

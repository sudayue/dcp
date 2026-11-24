/** @brief 控制端到节点的 v12 正式发布客户端与流所有权测试。 */
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/errno.pb.h>
#include <brpc/server.h>
#include <bthread/bthread.h>
#include <gtest/gtest.h>

#include "dcp/ProtocolVersion.h"
#include "node/NodeService.h"
#include "node_execution.pb.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginRegistrationTestSupport.h"
#include "support/ScopeExit.h"
#include "support/TaskStreamTestPeer.h"
#include "support/WorkerTaskTestServer.h"
#include "task/NodeExecutionClient.h"
#include "task/TaskCoordinator.h"
#include "task/TaskPublication.h"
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
class PublicationConfirmationService final : public dcp::node::NodeExecutionService,
                                             public dcp::execution::ExecutionControlService
{
public:
    explicit PublicationConfirmationService(
        std::shared_ptr<storage::FileStore> files, PluginAdvertisement definition = test::TestDescriptor()
    )
        : m_definition(std::move(definition))
        , m_streams(TaskStreamOptions{std::move(files)})
    {
        if (m_server.AddService(static_cast<dcp::node::NodeExecutionService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) !=
                0 ||
            m_server.AddService(
                static_cast<dcp::execution::ExecutionControlService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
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
        google::protobuf::RpcController* raw, const dcp::task::TaskAssignment* request,
        dcp::task::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++publications;
        std::string error;
        auto metadata = protocol::ReadAssignment(*request, error);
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
        contract.request.inputSize = TaskStream::ReadInputSize(
            *static_cast<brpc::Controller*>(raw), m_definition.publishedLimits.maxInputBytes, error
        );
        if (!contract.request.inputSize) {
            raw->SetFailed(error);
            return;
        }
        contract.request.maxInputSize = m_definition.publishedLimits.maxInputBytes;
        contract.request.maxResultSize = m_definition.publishedLimits.maxResultBytes;
        contract.request.deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(request->remaining_timeout());
        TaskStreamExecutorCallbacks callbacks;
        callbacks.execute = [this](TaskRequest, const TaskDone& complete) {
            ++executions;
            if (returnedFailure) {
                complete(TaskOutcome{*returnedFailure, "远端明确业务失败"});
                return;
            }
            complete(TaskOutcome::Failed(ExecutionCode::kInternal, "应答不确定时不应发送输入"));
        };
        auto session =
            m_streams.Accept(*static_cast<brpc::Controller*>(raw), std::move(contract), std::move(callbacks));
        EXPECT_TRUE(session);

        if (publicationDelay > 0) {
            bthread_usleep(static_cast<long long>(publicationDelay) * 1000);
        }
        if (session && !invalidPublicationResponse) {
            const auto remaining = acceptedRemaining.value_or(request->remaining_timeout());
            response->set_remaining_timeout(expandedDeadline ? request->remaining_timeout() + 1000 : remaining);
        }
        if (!invalidPublicationResponse && losePublicationReply) {
            static_cast<brpc::Controller*>(raw)->SetFailed(brpc::EEOF, "发布已接纳后丢失应答");
        }
    }
    void QueryExecutionState(
        google::protobuf::RpcController*, const dcp::execution::QueryExecutionStateRequest* request,
        dcp::execution::ExecutionStateResponse* response, google::protobuf::Closure* done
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
            protocol::WriteExecutionState(
                {wrongTask ? GenerateUuidV4() : publishedTaskId, phase, ExecutionCode::kNotDispatched, {}, {}},
                response->mutable_state()
            );
        } else {
            response->set_unknown(true);
        }
    }

    bool known = true;
    std::optional<ExecutionFailure> returnedFailure;
    bool wrongTask = false;
    bool invalidQueryResponse = false;
    bool invalidPublicationResponse = false;
    bool losePublicationReply = true;
    bool expandedDeadline = false;
    std::optional<std::uint64_t> acceptedRemaining;
    int publicationDelay = 0;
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
    void CloseStreams() { m_streams.Close(); }
    bool WaitDrained(std::chrono::milliseconds timeout) { return m_streams.WaitDrained(timeout); }

private:
    PluginAdvertisement m_definition;
    TaskStream m_streams;
    brpc::Server m_server;
};

/** @brief 接受真实上游流后调用正式 OpenStream，只观察握手，不发送输入。 */
class DeadlinePublicationRelay final : public dcp::node::NodeExecutionService
{
public:
    DeadlinePublicationRelay(
        NodeDispatchTarget target, std::chrono::steady_clock::time_point deadline,
        std::function<bool(const NodeSessionIdentity&)> current = {},
        NodeExecutionClient::ConfirmedExit confirmedExit = {}
    )
        : m_target(std::move(target))
        , m_deadline(deadline)
        , m_client({}, std::move(current), std::move(confirmedExit))
    {
        if (m_server.AddService(this, brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
            m_server.Start("127.0.0.1:0", nullptr) != 0) {
            throw std::runtime_error("握手期限中转测试服务启动失败");
        }
    }
    ~DeadlinePublicationRelay() override
    {
        Close();
        m_server.Stop(0);
        m_server.Join();
        test::RequireTestDrain(WaitDrained(3s), "握手期限中转流");
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }
    void Close() { m_relay.Close(); }
    bool WaitDrained(std::chrono::milliseconds timeout) { return m_relay.WaitDrained(timeout); }
    void PublishTask(
        google::protobuf::RpcController* raw, const dcp::task::TaskAssignment* request,
        dcp::task::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard completion(done);
        ++publications;
        std::string error;
        auto metadata = protocol::ReadAssignment(*request, error);
        const auto inputSize =
            TaskStream::ReadInputSize(*static_cast<brpc::Controller*>(raw), m_target.operation.maxInputBytes, error);
        if (!metadata || !inputSize) {
            raw->SetFailed("握手期限中转输入非法：" + error);
            return;
        }
        TaskStreamContract contract;
        contract.request = {
            metadata->requestId, *inputSize, m_target.operation.maxInputBytes, m_target.operation.maxResultBytes,
            m_deadline
        };
        contract.selection = metadata->selection;
        contract.pluginInstanceId = metadata->binding.pluginInstanceId;
        contract.inputEncoding = PayloadEncoding::kProtobuf;
        contract.outputEncoding = PayloadEncoding::kProtobuf;
        TaskRelayCallbacks callbacks;
        callbacks.complete = [](TaskReport) {};
        auto session = m_relay.Accept(*static_cast<brpc::Controller*>(raw), contract, std::move(callbacks));
        if (!session) {
            raw->SetFailed("握手期限中转无法接纳上游流");
            return;
        }
        auto opened = m_client.OpenStream(m_target, std::move(*metadata), *session, contract);
        observed.set_value(opened);
        if (const auto* failure = std::get_if<TaskReport>(&opened)) {
            Reject(*session, *failure, *response);
            return;
        }
        auto bound = std::get<TaskStreamContract>(std::move(opened));
        if (!session->BindContract(bound) || !session->ConfirmHandshake()) {
            Reject(*session, TaskReport::Failed(ExecutionCode::kNotDispatched, "握手期限中转合同未绑定"), *response);
            return;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   bound.request.deadline - std::chrono::steady_clock::now()
        )
                                   .count();
        if (remaining <= 0) {
            Reject(*session, TaskReport::Failed(ExecutionCode::kTimeout, "握手期限中转已经到期"), *response);
            return;
        }
        response->set_remaining_timeout(static_cast<std::uint64_t>(remaining));
    }
    std::atomic<int> publications{0};
    std::promise<std::variant<TaskStreamContract, TaskReport>> observed;

private:
    static void Reject(TaskRelay::Session& session, const TaskReport& failure, dcp::task::BoundTaskResponse& response)
    {
        session.RejectHandshake(failure);
        protocol::WriteExecutionError(
            std::get<execution_contract::ExecutionFailure>(failure.value), failure.message, response.mutable_error()
        );
    }
    NodeDispatchTarget m_target;
    std::chrono::steady_clock::time_point m_deadline;
    NodeExecutionClient m_client;
    TaskRelay m_relay;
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
            m_server.Endpoint(), m_server.instanceId, m_server.advertisement.contract.release,
            test::EnableAllOperations(m_server.advertisement).enabledOperations.front(), m_server.instanceId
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

TEST_F(NodeExecutionClientTest, ReceivedBusinessFailureKeepsContinuationEvenIfTheParentIsAlreadyDrained)
{
    for (const auto code : {ExecutionCode::kTimeout, ExecutionCode::kExecutionFailed}) {
        SCOPED_TRACE(static_cast<int>(code));
        PublicationConfirmationService downstream(m_files);
        downstream.losePublicationReply = false;
        downstream.phase = execution_contract::ExecutionPhase::kDrained;
        downstream.returnedFailure =
            ExecutionFailure::Create(code, "子执行尚未退出", 17, execution_contract::ExecutionFact::kMayContinue);
        auto target = Target();
        target.endpoint = downstream.Endpoint();
        NodeExecutionClient client;
        std::promise<ExecutionOutcome> completed;
        auto result = completed.get_future();
        Publish(client, target, test::TestInvocation(), std::chrono::steady_clock::now() + 2s, [&](auto outcome) {
            completed.set_value(std::move(outcome));
        });
        ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
        const auto outcome = result.get();
        ASSERT_FALSE(outcome.IsSucceeded());
        EXPECT_EQ(std::get<ExecutionFailure>(outcome.value), *downstream.returnedFailure);
        EXPECT_EQ(outcome.message, "远端明确业务失败");
        EXPECT_EQ(downstream.queries.load(), 0);
        EXPECT_EQ(downstream.publications.load(), 1);
        EXPECT_EQ(downstream.executions.load(), 1);
    }
}

TEST_F(NodeExecutionClientTest, OpenStreamConsumesPublicationDeadlineWithoutSendingInputOrRepublishing)
{
    struct DeadlineCase
    {
        const char* name;
        std::optional<std::uint64_t> remaining;
        int delayMs;
        bool expand;
        ExecutionCode code;
    };
    const std::array<DeadlineCase, 5> cases{{
        {"短期限包含本跳耗时", 1000, 200, false, ExecutionCode::kSucceeded},
        {"原期限不得扩大", std::nullopt, 30, false, ExecutionCode::kSucceeded},
        {"零期限拒绝", 0, 0, false, ExecutionCode::kTransportFailure},
        {"扩大期限拒绝", std::nullopt, 0, true, ExecutionCode::kTransportFailure},
        {"合法期限已由往返耗尽", 10, 100, false, ExecutionCode::kTimeout},
    }};
    for (const auto& scenario : cases) {
        SCOPED_TRACE(scenario.name);
        PublicationConfirmationService downstream(m_files);
        downstream.losePublicationReply = false;
        downstream.acceptedRemaining = scenario.remaining;
        downstream.publicationDelay = scenario.delayMs;
        downstream.expandedDeadline = scenario.expand;
        auto target = Target();
        target.endpoint = downstream.Endpoint();
        const auto originalDeadline = std::chrono::steady_clock::now() + 3s;
        DeadlinePublicationRelay upstream(target, originalDeadline);
        auto observed = upstream.observed.get_future();
        TaskStream source(TaskStreamOptions{m_files});
        test::ScopeExit cleanup([&] {
            source.Close();
            upstream.Close();
            downstream.CloseStreams();
            test::RequireTestDrain(source.WaitDrained(3s), "握手期限来源流");
            test::RequireTestDrain(upstream.WaitDrained(3s), "握手期限中转流");
            test::RequireTestDrain(downstream.WaitDrained(3s), "握手期限节点流");
        });
        auto invocation = test::TestInvocation("{}");
        const auto taskId = GenerateUuidV4();
        invocation.assignment.binding = {
            taskId, taskId, GenerateUuidV4(), target.nodeInstanceId, target.pluginInstanceId
        };
        invocation.deadline = originalDeadline;
        TaskStreamContract contract;
        contract.request = {
            invocation.assignment.requestId, 2U, target.operation.maxInputBytes, target.operation.maxResultBytes,
            originalDeadline
        };
        contract.selection = invocation.assignment.selection;
        contract.pluginInstanceId = target.pluginInstanceId;
        contract.inputEncoding = PayloadEncoding::kProtobuf;
        contract.outputEncoding = PayloadEncoding::kProtobuf;
        brpc::Channel channel;
        brpc::ChannelOptions options;
        options.max_retry = 0;
        options.timeout_ms = 3000;
        ASSERT_EQ(channel.Init(upstream.Endpoint().c_str(), &options), 0);
        brpc::Controller controller;
        controller.set_timeout_ms(3000);
        controller.set_max_retry(0);
        controller.set_backup_request_ms(-1);
        TaskStreamSourceCallbacks callbacks;
        callbacks.complete = [](TaskOutcome) {};
        auto session = test::TaskStreamTestPeer::CreateSource(
            source, controller, contract, std::move(invocation.input), std::move(callbacks)
        );
        ASSERT_TRUE(session);
        dcp::task::TaskAssignment request;
        protocol::WriteAssignment(invocation.assignment, originalDeadline, &request);
        dcp::task::BoundTaskResponse response;
        channel.CallMethod(
            dcp::node::NodeExecutionService::descriptor()->FindMethodByName("PublishTask"), &controller, &request,
            &response, nullptr
        );
        ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
        ASSERT_EQ(observed.wait_for(0ms), std::future_status::ready);
        const auto opened = observed.get();
        if (scenario.code == ExecutionCode::kSucceeded) {
            ASSERT_TRUE(std::holds_alternative<TaskStreamContract>(opened));
            ASSERT_TRUE(response.has_remaining_timeout());
            EXPECT_FALSE(response.has_error());
            const auto& bound = std::get<TaskStreamContract>(opened);
            EXPECT_LE(bound.request.deadline, originalDeadline);
            EXPECT_EQ(bound.request.requestId, contract.request.requestId);
            EXPECT_EQ(bound.selection, contract.selection);
            EXPECT_EQ(bound.pluginInstanceId, contract.pluginInstanceId);
            if (scenario.remaining) {
                const auto latestRemaining =
                    std::chrono::milliseconds(*scenario.remaining) - std::chrono::milliseconds(scenario.delayMs) + 50ms;
                EXPECT_LE(response.remaining_timeout(), static_cast<std::uint64_t>(latestRemaining.count()));
                EXPECT_LE(bound.request.deadline - std::chrono::steady_clock::now(), latestRemaining);
            }
        } else {
            ASSERT_TRUE(std::holds_alternative<TaskReport>(opened));
            EXPECT_EQ(std::get<TaskReport>(opened).Code(), scenario.code);
            EXPECT_FALSE(response.has_remaining_timeout());
            ASSERT_TRUE(response.has_error());
            execution_contract::ExecutionFailure failure;
            std::string message;
            ASSERT_TRUE(protocol::ReadExecutionError(response.error(), failure, message));
            EXPECT_EQ(failure.code, scenario.code);
        }
        // 故意不调用 StartInput；观察握手不会产生正文、执行或透明重发。
        EXPECT_EQ(upstream.publications.load(), 1);
        EXPECT_EQ(downstream.publications.load(), 1);
        EXPECT_EQ(downstream.executions.load(), 0);
        EXPECT_EQ(downstream.queries.load(), scenario.code == ExecutionCode::kTransportFailure ? 1 : 0);
        cleanup.Run();
        EXPECT_EQ(source.Snapshot().sessions, 0U);
        EXPECT_EQ(m_files->UsedSize(), 0U);
    }
}

TEST_F(NodeExecutionClientTest, OpenStreamPredicateExceptionsProveNotStartedBeforeEitherCacheCheck)
{
    for (const bool standardException : {true, false}) {
        for (const int throwOnCheck : {1, 2}) {
            SCOPED_TRACE(standardException);
            SCOPED_TRACE(throwOnCheck);
            auto checks = std::make_shared<std::atomic<int>>(0);
            const auto deadline = std::chrono::steady_clock::now() + 3s;
            DeadlinePublicationRelay upstream(
                Target(), deadline,
                [checks, standardException, throwOnCheck](const auto&) {
                    if (++*checks == throwOnCheck) {
                        if (standardException) {
                            throw std::runtime_error("节点目录复核异常");
                        }
                        throw 17;
                    }
                    return true;
                }
            );
            auto observed = upstream.observed.get_future();
            auto target = Target();
            target.endpoint = upstream.Endpoint();
            auto completed = std::make_shared<std::promise<ExecutionOutcome>>();
            auto result = completed->get_future();
            auto notifications = std::make_shared<std::atomic<int>>(0);
            NodeExecutionClient source;
            test::ScopeExit cleanup([&] {
                upstream.Close();
                test::RequireTestDrain(m_streams->WaitDrained(2s), "目录复核异常来源流");
                test::RequireTestDrain(upstream.WaitDrained(2s), "目录复核异常中转流");
            });
            Publish(
                source, target, test::TestInvocation(), deadline,
                [completed, notifications](ExecutionOutcome outcome) {
                    if (++*notifications == 1) {
                        completed->set_value(std::move(outcome));
                    }
                }
            );
            ASSERT_EQ(observed.wait_for(2s), std::future_status::ready);
            const auto opened = observed.get();
            ASSERT_TRUE(std::holds_alternative<TaskReport>(opened));
            const auto& report = std::get<TaskReport>(opened);
            EXPECT_EQ(report.Code(), ExecutionCode::kInternal);
            EXPECT_TRUE(report.WasNotStarted());
            EXPECT_FALSE(report.ExecutionMayContinue());
            ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
            const auto outcome = result.get();
            EXPECT_EQ(outcome.Code(), ExecutionCode::kInternal);
            EXPECT_TRUE(outcome.WasNotStarted());
            EXPECT_EQ(checks->load(), throwOnCheck);
            EXPECT_EQ(notifications->load(), 1);
            EXPECT_EQ(upstream.publications.load(), 1);
            EXPECT_EQ(m_server.calls.load(), 0);
        }
    }
}

TEST_F(NodeExecutionClientTest, OpenStreamReportsOnlyConfirmedExitAfterUncertainPublication)
{
    for (const bool known : {false, true}) {
        SCOPED_TRACE(known);
        PublicationConfirmationService downstream(m_files);
        downstream.invalidPublicationResponse = true;
        downstream.known = known;
        auto downstreamTarget = Target();
        downstreamTarget.endpoint = downstream.Endpoint();
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        int confirmedExits = 0;
        DeadlinePublicationRelay upstream(
            downstreamTarget, deadline, {},
            [&](const execution_contract::ExecutionState& state, const std::string& reporter) {
                EXPECT_EQ(state.taskId, downstream.publishedTaskId);
                EXPECT_EQ(state.phase, execution_contract::ExecutionPhase::kDrained);
                EXPECT_EQ(reporter, downstreamTarget.nodeInstanceId);
                ++confirmedExits;
            }
        );
        auto observed = upstream.observed.get_future();
        auto target = Target();
        target.endpoint = upstream.Endpoint();
        NodeExecutionClient source;
        auto completed = std::make_shared<std::promise<ExecutionOutcome>>();
        auto result = completed->get_future();
        test::ScopeExit cleanup([&] {
            upstream.Close();
            downstream.CloseStreams();
            test::RequireTestDrain(m_streams->WaitDrained(2s), "不确定发布来源流");
            test::RequireTestDrain(upstream.WaitDrained(2s), "不确定发布中转流");
            test::RequireTestDrain(downstream.WaitDrained(2s), "不确定发布节点流");
        });
        Publish(source, target, test::TestInvocation(), deadline, [completed](ExecutionOutcome outcome) {
            completed->set_value(std::move(outcome));
        });
        ASSERT_EQ(observed.wait_for(2s), std::future_status::ready);
        const auto opened = observed.get();
        ASSERT_TRUE(std::holds_alternative<TaskReport>(opened));
        const auto& report = std::get<TaskReport>(opened);
        EXPECT_EQ(report.Code(), ExecutionCode::kTransportFailure);
        EXPECT_EQ(report.ExecutionMayContinue(), !known);
        EXPECT_FALSE(report.WasNotStarted());
        EXPECT_EQ(confirmedExits, known ? 1 : 0);
        ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
        const auto outcome = result.get();
        EXPECT_EQ(outcome.Code(), ExecutionCode::kTransportFailure);
        EXPECT_FALSE(outcome.WasNotStarted());
        if (!known) {
            EXPECT_TRUE(outcome.ExecutionMayContinue());
        }
        EXPECT_EQ(downstream.publications.load(), 1);
        EXPECT_EQ(downstream.queries.load(), 1);
        EXPECT_EQ(downstream.executions.load(), 0);
    }
}

TEST_F(NodeExecutionClientTest, RootPredicateExceptionsNotifyOnceWithoutPublishing)
{
    for (const bool standardException : {true, false}) {
        for (const int throwOnCheck : {1, 2}) {
            SCOPED_TRACE(standardException);
            SCOPED_TRACE(throwOnCheck);
            int checks = 0;
            NodeExecutionClient client({}, [&](const auto&) {
                if (++checks == throwOnCheck) {
                    if (standardException) {
                        throw std::runtime_error("节点目录复核异常");
                    }
                    throw 17;
                }
                return true;
            });
            auto completed = std::make_shared<std::promise<ExecutionOutcome>>();
            auto result = completed->get_future();
            auto notifications = std::make_shared<std::atomic<int>>(0);
            Publish(
                client, Target(), test::TestInvocation(), std::chrono::steady_clock::now() + 2s,
                [completed, notifications](ExecutionOutcome outcome) {
                    if (++*notifications == 1) {
                        completed->set_value(std::move(outcome));
                    }
                }
            );
            const auto outcome = result.get();
            EXPECT_EQ(outcome.Code(), ExecutionCode::kInternal);
            EXPECT_TRUE(outcome.WasNotStarted());
            EXPECT_EQ(checks, throwOnCheck);
            EXPECT_EQ(notifications->load(), 1);
            EXPECT_EQ(client.ChannelCount(), 0U);
        }
    }
    EXPECT_EQ(m_server.calls.load(), 0);
}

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
    dcp::node::NodeExecutionService_Stub stub(old.get());
    dcp::node::WorkerProbeRequest request;
    request.set_protocol_version(protocol::kRpcVersion);
    dcp::node::WorkerProbeResponse response;
    brpc::Controller controller;
    controller.set_max_retry(0);
    stub.WorkerProbe(&controller, &request, &response, nullptr);
    EXPECT_FALSE(controller.Failed());
    EXPECT_EQ(response.instance_id(), m_server.instanceId);
    old.reset();
    EXPECT_TRUE(lifetime.expired());
}

TEST_F(NodeExecutionClientTest, RetiredNodeCannotRepopulateCacheOrEvictReplacement)
{
    const auto original = Target();
    auto replacement = original;
    replacement.nodeInstanceId = GenerateUuidV4();
    auto currentInstanceId = original.nodeInstanceId;
    NodeExecutionClient client({}, [&](const NodeSessionIdentity& session) {
        return session.endpoint == original.endpoint && session.instanceId == currentInstanceId;
    });
    auto borrowed = NodeExecutionClientTestPeer::Acquire(client, original);
    ASSERT_NE(borrowed, nullptr);
    EXPECT_EQ(client.ChannelCount(), 1U);

    currentInstanceId = replacement.nodeInstanceId;
    ASSERT_TRUE(client.RemoveChannel(original));
    auto late = NodeExecutionClientTestPeer::Acquire(client, original);
    ASSERT_NE(late, nullptr);
    EXPECT_EQ(client.ChannelCount(), 0U);
    auto current = NodeExecutionClientTestPeer::Acquire(client, replacement);
    EXPECT_EQ(client.ChannelCount(), 1U);
    EXPECT_NE(late, NodeExecutionClientTestPeer::Acquire(client, original));
    NodeExecutionClientTestPeer::Evict(client, original, borrowed);
    EXPECT_EQ(client.ChannelCount(), 1U);
    EXPECT_EQ(current, NodeExecutionClientTestPeer::Acquire(client, replacement));
}

TEST_F(NodeExecutionClientTest, RetirementDuringChannelCreationPreventsLateInsertion)
{
    bool current = true;
    NodeExecutionClient client({}, [&](const NodeSessionIdentity&) {
        const bool observed = current;
        // 首次查询后目录即退役，模拟清理通知早于锁外 Channel 初始化结束。
        current = false;
        return observed;
    });
    auto borrowed = NodeExecutionClientTestPeer::Acquire(client, Target());
    ASSERT_NE(borrowed, nullptr);
    EXPECT_EQ(client.ChannelCount(), 0U);
}

TEST_F(NodeExecutionClientTest, LookupRemovesRetiredCacheBeforeRemovalNotification)
{
    bool current = true;
    NodeExecutionClient client({}, [&](const NodeSessionIdentity&) { return current; });
    auto borrowed = NodeExecutionClientTestPeer::Acquire(client, Target());
    ASSERT_NE(borrowed, nullptr);
    current = false;
    EXPECT_EQ(borrowed, NodeExecutionClientTestPeer::Acquire(client, Target()));
    EXPECT_EQ(client.ChannelCount(), 0U);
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

TEST_F(NodeExecutionClientTest, AppliedPublicationReplyLossReclaimsRootAfterConfirmedExitAndTransportDrain)
{
    PublicationConfirmationService server(m_files);
    const NodeSessionIdentity worker{server.Endpoint(), GenerateUuidV4()};
    NodeService nodes(NodeServiceOptions{});
    ASSERT_TRUE(nodes.Start());
    ASSERT_TRUE(nodes.RegisterNode(worker.endpoint, worker.instanceId, 1).accepted);
    const NodePluginReport report{
        worker, {{GenerateUuidV4(), "127.0.0.1:9501", "测试插件", test::EnableAllOperations(m_server.advertisement)}}, 1
    };
    ASSERT_TRUE(nodes.ApplyReleaseReport(report).accepted);
    TaskPublication publication(nodes, TaskPublicationOptions{{}, TaskStreamOptions{m_files}, {}});
    TaskCoordinator tasks(
        GenerateUuidV4(), nodes,
        [&](NodeDispatchTarget target, BoundExecution execution, TaskPayloadReceiverFactory receive, TaskDone done) {
            publication.Execute(target, std::move(execution), std::move(receive), std::move(done));
        }
    );
    publication.BindCoordinator(tasks);
    payload::Payload input(std::string("{}"));
    auto selected = nodes.PrepareRoot(
        {m_server.advertisement.contract.release.pluginId, PayloadEncoding::kProtobuf, input.ByteSize(),
         m_server.advertisement.publishedLimits.maxResultBytes}
    );
    ASSERT_TRUE(std::holds_alternative<RootSelection>(selected));
    const auto rootId = GenerateUuidV4();
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    ASSERT_FALSE(tasks.AdmitRoot(
        rootId, {GenerateUuidV4(), std::get<RootSelection>(std::move(selected)), deadline, input.ByteSize()}
    ));
    std::promise<TaskOutcome> completed;
    auto result = completed.get_future();
    test::ScopeExit cleanup([&] {
        publication.Close();
        test::RequireTestDrain(
            publication.WaitDrainedUntil(std::chrono::steady_clock::now() + 2s), "发布补查根任务通信流"
        );
    });
    TaskCoordinator::RootExecutionCallbacks callbacks;
    callbacks.done = [&](TaskOutcome outcome) {
        tasks.FinishRoot(rootId);
        const auto snapshot = tasks.Snapshot();
        EXPECT_EQ(snapshot.awaitingExecutionExit, 0U);
        EXPECT_EQ(snapshot.activeCalls, 1U);
        completed.set_value(std::move(outcome));
    };
    ASSERT_TRUE(tasks.TryExecuteRoot(rootId, input, std::move(callbacks)));
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTransportFailure);
    EXPECT_FALSE(outcome.IsSucceeded());
    EXPECT_FALSE(outcome.ExecutionMayContinue());
    EXPECT_FALSE(outcome.WasNotStarted());
    EXPECT_EQ(server.queriedTaskId, server.publishedTaskId);
    EXPECT_EQ(server.queriedNodeId, worker.instanceId);
    EXPECT_EQ(server.publications.load(), 1);
    EXPECT_EQ(server.queries.load(), 1);
    EXPECT_EQ(server.executions.load(), 0);
    EXPECT_TRUE(tasks.WaitDrained(2s));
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
    target.release.version += "+other";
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

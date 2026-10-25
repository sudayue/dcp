/** @brief 两级真实端口复用时的直接交付实例隔离测试。 */
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <bthread/bthread.h>
#include <gtest/gtest.h>

#include "dcp/ProtocolVersion.h"
#include "execution/ExecutionControlClient.h"
#include "execution/ExecutionPublication.h"
#include "execution/NodeExecutionRpc.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginInvocationRpc.h"
#include "execution/PluginRegistrationRpc.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "support/ExecutionFixture.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginRegistrationTestSupport.h"
#include "support/PortUtils.h"
#include "support/ScopeExit.h"
#include "task/NodeExecutionClient.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;
class CountingPlugin final : public plugin::Plugin
{
public:
    CountingPlugin(PluginAdvertisement publication, std::atomic<int>& calls)
        : plugin::Plugin(publication.contract, publication.displayName, publication.publishedLimits)
        , m_calls(calls)
    {
    }
    plugin::ExecutorOutcome Execute(const plugin::ExecutionRequest&, const plugin::PluginExecutionContext&) override
    {
        ++m_calls;
        return plugin::ExecutorOutcome::Succeeded("{}");
    }

private:
    std::atomic<int>& m_calls;
};

struct ReceivedAcknowledgementGate
{
    std::promise<void> reached;
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    std::promise<TaskReport> terminal;
    std::atomic<bool> terminalNotified{false};
    std::atomic<int> received{0};
};

/** @brief 使用正式发布合同及任务服务，在接管 ACK 后、转发 ACK 前门控真实中转。 */
class GatedPublication final : public dcp::node::NodeExecutionService
{
public:
    GatedPublication(
        dcp::NodeExecutionService& tasks, NodeExecutionRpc& control, std::shared_ptr<ReceivedAcknowledgementGate> gate
    )
        : m_tasks(tasks)
        , m_control(control)
        , m_gate(std::move(gate))
    {
    }
    void WorkerProbe(
        google::protobuf::RpcController* controller, const dcp::node::WorkerProbeRequest* request,
        dcp::node::WorkerProbeResponse* response, google::protobuf::Closure* done
    ) override
    {
        m_control.WorkerProbe(controller, request, response, done);
    }
    void PublishTask(
        google::protobuf::RpcController* raw, const dcp::task::TaskAssignment* request,
        dcp::task::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard completion(done);
        std::string error;
        auto metadata = protocol::ReadAssignment(*request, error);
        if (!metadata) {
            raw->SetFailed(error);
            return;
        }

        const auto receivedAt = std::chrono::steady_clock::now();
        // 本跳准入缩短请求期限；与算法自身预算分别表达，交付握手使用这个实际期限。
        const auto deadline =
            std::min(receivedAt + std::chrono::milliseconds(request->remaining_timeout()), receivedAt + 250ms);
        const auto inputSize = TaskStream::ReadInputSize(*static_cast<brpc::Controller*>(raw), 1024 * 1024, error);
        if (!inputSize) {
            raw->SetFailed(error);
            return;
        }
        auto prepared = m_tasks.PrepareTask(*metadata, *inputSize, deadline);
        if (const auto* failure = std::get_if<TaskReport>(&prepared)) {
            raw->SetFailed(failure->message);
            return;
        }
        auto task = std::get<std::shared_ptr<dcp::NodeExecutionService::Task>>(std::move(prepared));
        auto contract = task->Contract();
        TaskRelayCallbacks callbacks;
        callbacks.classifyFailure = [task](TaskReport report) { return task->ClassifyFailure(std::move(report)); };
        callbacks.resultReceived = [task, gate = m_gate](TaskReport report) {
            task->RecordDelivery(std::move(report));
            ++gate->received;
            gate->reached.set_value();
            gate->released.wait();
        };
        callbacks.complete = [task, gate = m_gate](TaskReport report) {
            task->Complete(report);
            if (!gate->terminalNotified.exchange(true)) {
                gate->terminal.set_value(std::move(report));
            }
        };
        auto session = m_relay.Accept(*static_cast<brpc::Controller*>(raw), contract, std::move(callbacks));
        if (!session) {
            raw->SetFailed("门控发布无法接纳中转流");
            return;
        }
        brpc::Channel channel;
        brpc::ChannelOptions options;
        options.max_retry = 0;
        options.timeout_ms = 1000;
        if (channel.Init(task->Target().rpcEndpoint.c_str(), &options) != 0) {
            raw->SetFailed("门控交付无法建立插件通道");
            return;
        }
        brpc::Controller downstream;
        downstream.set_timeout_ms(1000);
        downstream.set_max_retry(0);
        downstream.set_backup_request_ms(-1);
        if (!session->Bind(downstream) || !m_tasks.BeginDelivery(task, session->Cancellation())) {
            raw->SetFailed("门控任务已关闭或已交付");
            return;
        }
        dcp::task::TaskAssignment assignment;
        protocol::WriteAssignment(*metadata, task->Deadline(), &assignment);
        dcp::task::BoundTaskResponse accepted;
        channel.CallMethod(
            dcp::task::PluginExecutionService::descriptor()->FindMethodByName("ExecuteTask"), &downstream, &assignment,
            &accepted, nullptr
        );
        if (downstream.Failed() || !accepted.has_remaining_timeout() || !session->ConfirmHandshake()) {
            session->Cancel();
            raw->SetFailed("门控交付插件握手失败");
            return;
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) {
            session->Cancel();
            raw->SetFailed("门控交付握手期限已到");
            return;
        }
        response->set_remaining_timeout(static_cast<std::uint64_t>(remaining));
    }
    void Close() { m_relay.Close(); }
    bool WaitDrained(std::chrono::milliseconds timeout) { return m_relay.WaitDrained(timeout); }

private:
    dcp::NodeExecutionService& m_tasks;
    NodeExecutionRpc& m_control;
    std::shared_ptr<ReceivedAcknowledgementGate> m_gate;
    TaskRelay m_relay;
};

class NativeNode
{
public:
    NativeNode(
        std::string id, const std::string& endpoint, std::shared_ptr<ReceivedAcknowledgementGate> gate = {},
        PluginServiceOptions pluginOptions = {}
    )
        : id(std::move(id))
        , plugins(std::move(pluginOptions), directory)
        , tasks({}, plugins)
        , registration(plugins)
        , publication(tasks)
        , rpc(tasks, publication, this->id)
        , invocation(tasks, this->id, 1024 * 1024)
    {
        tasks.ConfigureTasks(
            this->id, [this] { return control; },
            [](const auto&, auto&) { return std::optional<execution_contract::ExecutionOutcome>{}; }
        );
        tasks.ConfigureLifecycle(
            [](const auto& token, const auto& task) {
                return ExecutionControlClient(token.rpcEndpoint).Query(task, token.instanceId);
            },
            [](const auto& token, const auto& task, auto reason) {
                return ExecutionControlClient(token.rpcEndpoint).Cancel(task, reason, token.instanceId);
            },
            [](const auto&, const auto&) { return true; }
        );
        EXPECT_TRUE(plugins.Start());
        EXPECT_TRUE(tasks.Start());
        EXPECT_EQ(server.AddService(&registration, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        if (gate) {
            gatedPublication = std::make_unique<GatedPublication>(tasks, rpc, std::move(gate));
            EXPECT_EQ(server.AddService(gatedPublication.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
            EXPECT_EQ(
                server.AddService(
                    static_cast<dcp::execution::ExecutionControlService*>(&rpc), brpc::SERVER_DOESNT_OWN_SERVICE
                ),
                0
            );
        } else {
            EXPECT_TRUE(rpc.RegisterServices(server));
        }
        EXPECT_TRUE(invocation.RegisterServices(server));
        EXPECT_EQ(server.Start(endpoint.c_str(), nullptr), 0);
        publication.SetReady(true);
    }
    ~NativeNode()
    {
        tasks.Close();
        rpc.CloseStreams();
        invocation.CloseStreams();
        if (gatedPublication) {
            gatedPublication->Close();
            EXPECT_TRUE(gatedPublication->WaitDrained(2s));
        }
        EXPECT_TRUE(tasks.Stop());
        server.Stop(0);
        server.Join();
        plugins.Stop();
    }
    std::string id;
    std::string control = GenerateUuidV4();
    PluginDirectory directory;
    PluginService plugins;
    NodeExecutionService tasks;
    PluginRegistrationRpc registration;
    ExecutionPublication publication;
    NodeExecutionRpc rpc;
    PluginInvocationRpc invocation;
    std::unique_ptr<GatedPublication> gatedPublication;
    brpc::Server server;
};

/** @brief 只在正式插件握手入口注入错误，不接收正文或领取执行权。 */
class HandshakeFailurePlugin final : public dcp::task::PluginExecutionService
{
public:
    void ExecuteTask(
        google::protobuf::RpcController* raw, const dcp::task::TaskAssignment* request,
        dcp::task::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        auto* controller = static_cast<brpc::Controller*>(raw);
        if (++calls == 1) {
            entered.set_value();
        }
        if (release.valid()) {
            release.wait();
        }
        if (rpcError != 0) {
            controller->SetFailed(rpcError, "注入插件握手 RPC 失败");
            return;
        }
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(request->remaining_timeout());
        if (!rejected.AcceptRejected(*controller, deadline)) {
            controller->SetFailed(brpc::EOVERCROWDED, "注入拒绝流容量不足");
            return;
        }
        protocol::WriteExecutionError(
            execution_contract::ExecutionFailure::Create(
                businessError, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
            ),
            "注入插件握手业务拒绝", response->mutable_error()
        );
    }
    int rpcError = 0;
    ExecutionCode businessError = ExecutionCode::kUnavailable;
    std::atomic<int> calls{0};
    std::promise<void> entered;
    std::shared_future<void> release;
    TaskRelay rejected;
};

TEST(ExecutionAccessTest, ProbeRejectsMissingOrWrongRequestVersionBeforeReturningIdentity)
{
    NativeNode node(GenerateUuidV4(), "127.0.0.1:0");
    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.timeout_ms = 1000;
    options.max_retry = 0;
    const auto endpoint = "127.0.0.1:" + std::to_string(node.server.listen_address().port);
    ASSERT_EQ(channel.Init(endpoint.c_str(), &options), 0);
    dcp::node::NodeExecutionService_Stub stub(&channel);
    for (const auto version : {0U, protocol::kRpcVersion - 1, protocol::kRpcVersion + 1, protocol::kRpcVersion}) {
        dcp::node::WorkerProbeRequest request;
        request.set_protocol_version(version);
        dcp::node::WorkerProbeResponse response;
        brpc::Controller controller;
        stub.WorkerProbe(&controller, &request, &response, nullptr);
        if (version == protocol::kRpcVersion) {
            EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
            EXPECT_EQ(response.protocol_version(), protocol::kRpcVersion);
            EXPECT_EQ(response.instance_id(), node.id);
            EXPECT_GT(response.capacity(), 0U);
        } else {
            EXPECT_TRUE(controller.Failed());
            EXPECT_NE(controller.ErrorText().find("版本不匹配"), std::string::npos);
            EXPECT_TRUE(response.instance_id().empty());
        }
    }
}

class PublicationHandshakeTest : public ::testing::TestWithParam<bool>
{
};

TEST_P(PublicationHandshakeTest, RpcAndBusinessFailuresKeepTheirPolicyAndNeverGrantExecution)
{
    struct Scenario
    {
        const char* name;
        int rpcError;
        ExecutionCode businessError;
        ExecutionCode expected;
        bool removed;
    };
    const std::array<Scenario, 9> scenarios{{
        {"RPC准入满", brpc::ELIMIT, ExecutionCode::kInternal, ExecutionCode::kUnavailable, false},
        {"RPC拥塞", brpc::EOVERCROWDED, ExecutionCode::kInternal, ExecutionCode::kUnavailable, false},
        {"RPC超时", brpc::ERPCTIMEDOUT, ExecutionCode::kInternal, ExecutionCode::kTimeout, false},
        {"RPC内部错误", brpc::EINTERNAL, ExecutionCode::kInternal, ExecutionCode::kInternal, false},
        {"连接关闭", brpc::EEOF, ExecutionCode::kInternal, ExecutionCode::kUnavailable, true},
        {"未建立流", brpc::EREQUEST, ExecutionCode::kInternal, ExecutionCode::kUnavailable, true},
        {"业务容量拒绝", 0, ExecutionCode::kUnavailable, ExecutionCode::kUnavailable, false},
        {"业务输入拒绝", 0, ExecutionCode::kInvalidArgument, ExecutionCode::kInvalidArgument, false},
        {"实例失配", 0, ExecutionCode::kInstanceMismatch, ExecutionCode::kUnavailable, true},
    }};
    for (const auto& scenario : scenarios) {
        SCOPED_TRACE(scenario.name);
        SCOPED_TRACE(GetParam() ? "Source" : "Relay");
        const auto directory = std::filesystem::temp_directory_path() / ("dcp-handshake-policy-" + GenerateUuidV4());
        test::ScopeExit removeFiles([&] { std::filesystem::remove_all(directory); });
        storage::FileStoreOptions options;
        options.directory = directory;
        options.minFreeSize = 0;
        auto files = std::make_shared<storage::FileStore>(options);
        TaskStream source(TaskStreamOptions{files});
        std::atomic<int> removals{0};
        PluginServiceOptions pluginOptions;
        pluginOptions.removedCallback = [&](const auto&) { ++removals; };
        const auto endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        NativeNode node(GenerateUuidV4(), endpoint, {}, std::move(pluginOptions));
        HandshakeFailurePlugin plugin;
        plugin.rpcError = scenario.rpcError;
        plugin.businessError = scenario.businessError;
        brpc::Server server;
        ASSERT_EQ(server.AddService(&plugin, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
        test::ScopeExit drain([&] {
            source.Close();
            node.rpc.CloseStreams();
            plugin.rejected.Close();
            server.Stop(0);
            server.Join();
            test::RequireTestDrain(source.WaitDrained(2s), "握手失败来源");
            test::RequireTestDrain(node.rpc.WaitStreamsDrained(2s), "握手失败中转");
            test::RequireTestDrain(plugin.rejected.WaitDrained(2s), "握手失败插件拒绝尾部");
            EXPECT_TRUE(node.tasks.Stop());
        });
        const auto pluginEndpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
        const auto instance = GenerateUuidV4();
        const auto definition = test::TestDescriptor();
        ASSERT_TRUE(dcp::test::RegisterPlugin(
                        node.directory,
                        test::EnabledRegistration(PluginInstanceAdvertisement{
                            instance, pluginEndpoint, "握手失败实例", test::EnableAllOperations(definition)
                        })
        )
                        .IsSuccess());
        auto invocation = test::TestInvocation("{}");
        const auto taskId = GenerateUuidV4();
        invocation.assignment.binding = {taskId, taskId, node.control, node.id, instance};
        invocation.deadline = std::chrono::steady_clock::now() + 2s;
        auto completion = std::make_shared<std::promise<TaskOutcome>>();
        auto result = completion->get_future();
        auto notifications = std::make_shared<std::atomic<int>>(0);
        const auto done = [completion, notifications](TaskOutcome outcome) {
            if (++*notifications == 1) {
                completion->set_value(std::move(outcome));
            }
        };
        NodeExecutionClient client;
        if (GetParam()) {
            node.publication.ExecuteLocal(std::move(invocation), source, {}, done);
        } else {
            client.ExecuteTaskAsync(
                {endpoint, node.id, definition.contract.release,
                 test::EnableAllOperations(definition).enabledOperations.front(), instance},
                std::move(invocation), source, {}, done
            );
        }
        ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
        const auto outcome = result.get();
        EXPECT_EQ(outcome.Code(), scenario.expected) << outcome.message;
        EXPECT_TRUE(outcome.WasNotStarted()) << outcome.message;
        EXPECT_EQ(node.plugins.IsCurrent({pluginEndpoint, instance}), !scenario.removed);
        EXPECT_EQ(removals.load(), scenario.removed ? 1 : 0);
        EXPECT_EQ(plugin.calls.load(), 1);
        EXPECT_EQ(node.tasks.CaptureDeliverySnapshot().executionClaimed, 0U);
        drain.Run();
        EXPECT_EQ(notifications->load(), 1);
        EXPECT_EQ(node.tasks.ActiveTaskCount(), 0U);
        EXPECT_EQ(source.Snapshot().sessions, 0U);
        EXPECT_EQ(files->UsedSize(), 0U);
    }
}

TEST_P(PublicationHandshakeTest, LateHandshakeFailureCannotRemoveAReplacementOrReplaceCancellation)
{
    for (const bool cancelFirst : {false, true}) {
        SCOPED_TRACE(cancelFirst);
        const auto directory = std::filesystem::temp_directory_path() / ("dcp-handshake-race-" + GenerateUuidV4());
        test::ScopeExit removeFiles([&] { std::filesystem::remove_all(directory); });
        storage::FileStoreOptions options;
        options.directory = directory;
        options.minFreeSize = 0;
        auto files = std::make_shared<storage::FileStore>(options);
        TaskStream source(TaskStreamOptions{files});
        std::atomic<int> removals{0};
        PluginServiceOptions pluginOptions;
        pluginOptions.removedCallback = [&](const auto&) { ++removals; };
        const auto endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        NativeNode node(GenerateUuidV4(), endpoint, {}, std::move(pluginOptions));
        HandshakeFailurePlugin plugin;
        plugin.rpcError = brpc::EEOF;
        std::promise<void> release;
        plugin.release = release.get_future().share();
        auto entered = plugin.entered.get_future();
        brpc::Server server;
        ASSERT_EQ(server.AddService(&plugin, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
        bool released = false;
        test::ScopeExit drain([&] {
            if (!released) {
                release.set_value();
            }
            source.Close();
            node.rpc.CloseStreams();
            plugin.rejected.Close();
            server.Stop(0);
            server.Join();
            test::RequireTestDrain(source.WaitDrained(2s), "迟到握手来源");
            test::RequireTestDrain(node.rpc.WaitStreamsDrained(2s), "迟到握手中转");
            test::RequireTestDrain(plugin.rejected.WaitDrained(2s), "迟到握手插件尾部");
            EXPECT_TRUE(node.tasks.Stop());
        });
        const auto pluginEndpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
        const auto instance = GenerateUuidV4();
        const auto definition = test::TestDescriptor();
        ASSERT_TRUE(dcp::test::RegisterPlugin(
                        node.directory,
                        test::EnabledRegistration(PluginInstanceAdvertisement{
                            instance, pluginEndpoint, "原握手实例", test::EnableAllOperations(definition)
                        })
        )
                        .IsSuccess());
        auto invocation = test::TestInvocation("{}");
        const auto taskId = GenerateUuidV4();
        invocation.assignment.binding = {taskId, taskId, node.control, node.id, instance};
        invocation.deadline = std::chrono::steady_clock::now() + 2s;
        auto completion = std::make_shared<std::promise<TaskOutcome>>();
        auto result = completion->get_future();
        auto notifications = std::make_shared<std::atomic<int>>(0);
        const auto done = [completion, notifications](TaskOutcome outcome) {
            if (++*notifications == 1) {
                completion->set_value(std::move(outcome));
            }
        };
        NodeExecutionClient client;
        if (GetParam()) {
            node.publication.ExecuteLocal(std::move(invocation), source, {}, done);
        } else {
            client.ExecuteTaskAsync(
                {endpoint, node.id, definition.contract.release,
                 test::EnableAllOperations(definition).enabledOperations.front(), instance},
                std::move(invocation), source, {}, done
            );
        }
        ASSERT_EQ(entered.wait_for(1s), std::future_status::ready);
        if (cancelFirst) {
            ASSERT_TRUE(node.tasks.CancelExecution(taskId, ExecutionCode::kCancelled));
            // 取消可内联完成并真实退役未授权记录；仍可见的快照必须保持取消终态。
            if (const auto state = node.tasks.QueryExecutionState(taskId)) {
                EXPECT_EQ(state->terminalCode, ExecutionCode::kCancelled);
            }
        }
        const auto replacement = GenerateUuidV4();
        const auto oldRegistration = node.directory.Find(instance);
        ASSERT_TRUE(oldRegistration);
        ASSERT_TRUE(node.directory.Remove(
            {pluginEndpoint, instance, oldRegistration->registrationSessionId},
            node_execution::PluginRemovalReason::kUnregistered
        ));
        ASSERT_TRUE(dcp::test::RegisterPlugin(
                        node.directory,
                        test::EnabledRegistration(PluginInstanceAdvertisement{
                            replacement, pluginEndpoint, "替换实例", test::EnableAllOperations(definition)
                        })
        )
                        .IsSuccess());
        // 直接目录撤销没有服务移除通知；迟到的旧实例故障也不能移除新会话。
        EXPECT_EQ(removals.load(), 0);
        release.set_value();
        released = true;
        ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
        const auto outcome = result.get();
        if (cancelFirst && GetParam()) {
            EXPECT_EQ(outcome.Code(), ExecutionCode::kCancelled);
        } else if (!cancelFirst) {
            // 目录观察器可先于旧 RPC 失败撤销未授权调用，两者都不能影响替换实例。
            EXPECT_TRUE(outcome.Code() == ExecutionCode::kUnavailable || outcome.Code() == ExecutionCode::kCancelled);
        }
        if (cancelFirst) {
            if (const auto state = node.tasks.QueryExecutionState(taskId)) {
                EXPECT_EQ(state->terminalCode, ExecutionCode::kCancelled);
            }
        }
        EXPECT_TRUE(node.plugins.IsCurrent({pluginEndpoint, replacement}));
        EXPECT_EQ(removals.load(), 0);
        EXPECT_EQ(plugin.calls.load(), 1);
        EXPECT_EQ(node.tasks.CaptureDeliverySnapshot().executionClaimed, 0U);
        drain.Run();
        EXPECT_EQ(notifications->load(), 1);
        EXPECT_EQ(node.tasks.ActiveTaskCount(), 0U);
        EXPECT_EQ(files->UsedSize(), 0U);
    }
}

INSTANTIATE_TEST_SUITE_P(SourceAndRelay, PublicationHandshakeTest, ::testing::Values(true, false));

/** @brief 只应答握手期限并注入本跳耗时，不读取正文或建立执行事实。 */
class DeadlineReplyPlugin final : public dcp::task::PluginExecutionService
{
public:
    explicit DeadlineReplyPlugin(bool enlarge)
        : m_enlarge(enlarge)
    {
    }
    void ExecuteTask(
        google::protobuf::RpcController* raw, const dcp::task::TaskAssignment* request,
        dcp::task::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++calls;
        requestedTimeout.store(request->remaining_timeout());
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(request->remaining_timeout());
        if (!relay.AcceptRejected(*static_cast<brpc::Controller*>(raw), deadline)) {
            raw->SetFailed("错误期限测试无法接纳握手流身份");
            return;
        }
        if (delayMs > 0) {
            bthread_usleep(static_cast<long long>(delayMs) * 1000);
        }
        const auto remaining = acceptedRemaining.value_or(echoDeadline ? request->remaining_timeout() : 0);
        response->set_remaining_timeout(m_enlarge ? request->remaining_timeout() + expansion : remaining);
    }
    std::atomic<int> calls{0};
    std::atomic<std::uint64_t> requestedTimeout{0};
    std::optional<std::uint64_t> acceptedRemaining;
    bool echoDeadline = false;
    int delayMs = 0;
    std::uint64_t expansion = 1;
    TaskRelay relay;

private:
    bool m_enlarge;
};

TEST(ExecutionDeadlineHandshakeTest, ZeroOrExpandedPluginDeadlineCannotOpenInputOrGrantExecution)
{
    const auto directory = std::filesystem::temp_directory_path() / ("dcp-invalid-handshake-" + GenerateUuidV4());
    struct Cleanup
    {
        std::filesystem::path directory;
        ~Cleanup() { std::filesystem::remove_all(directory); }
    } cleanup{directory};
    storage::FileStoreOptions files;
    files.directory = directory;
    files.minFreeSize = 0;
    auto store = std::make_shared<storage::FileStore>(files);
    for (const bool local : {false, true}) {
        for (const bool enlarge : {false, true}) {
            SCOPED_TRACE(local ? "Source" : "Relay");
            SCOPED_TRACE(enlarge);
            TaskStream streams(TaskStreamOptions{store});
            NodeExecutionClient client;
            const auto endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
            NativeNode node(GenerateUuidV4(), endpoint);
            DeadlineReplyPlugin plugin(enlarge);
            brpc::Server server;
            ASSERT_EQ(server.AddService(&plugin, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
            ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
            test::ScopeExit drain([&] {
                streams.Close();
                node.rpc.CloseStreams();
                plugin.relay.Close();
                server.Stop(0);
                server.Join();
                test::RequireTestDrain(streams.WaitDrained(2s), "非法插件握手来源");
                test::RequireTestDrain(node.rpc.WaitStreamsDrained(2s), "非法插件握手中转");
                test::RequireTestDrain(plugin.relay.WaitDrained(2s), "非法插件握手拒绝尾部");
                EXPECT_TRUE(node.tasks.Stop());
            });
            const auto pluginEndpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
            const auto instance = GenerateUuidV4();
            const auto definition = test::TestDescriptor();
            ASSERT_TRUE(dcp::test::RegisterPlugin(
                            node.directory,
                            test::EnabledRegistration(PluginInstanceAdvertisement{
                                instance, pluginEndpoint, "错误握手期限", test::EnableAllOperations(definition)
                            })
            )
                            .IsSuccess());
            auto invocation = test::TestInvocation("{}");
            const auto id = GenerateUuidV4();
            invocation.assignment.binding = {id, id, node.control, node.id, instance};
            invocation.deadline = std::chrono::steady_clock::now() + 2s;
            std::promise<TaskOutcome> completion;
            auto result = completion.get_future();
            const auto done = [&completion](TaskOutcome outcome) { completion.set_value(std::move(outcome)); };
            if (local) {
                node.publication.ExecuteLocal(std::move(invocation), streams, {}, done);
            } else {
                client.ExecuteTaskAsync(
                    {endpoint, node.id, definition.contract.release,
                     test::EnableAllOperations(definition).enabledOperations.front(), instance},
                    std::move(invocation), streams, {}, done
                );
            }
            ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
            const auto rejected = result.get();
            EXPECT_EQ(rejected.Code(), ExecutionCode::kUnavailable) << rejected.message;
            EXPECT_TRUE(rejected.WasNotStarted());
            EXPECT_EQ(plugin.calls.load(), 1);
            EXPECT_EQ(node.tasks.CaptureDeliverySnapshot().executionClaimed, 0U);
            EXPECT_FALSE(node.plugins.IsCurrent({pluginEndpoint, instance}));
            drain.Run();
            EXPECT_EQ(node.tasks.ActiveTaskCount(), 0U);
            EXPECT_EQ(store->UsedSize(), 0U);
        }
    }
}

TEST(ExecutionDeadlineHandshakeTest, PluginDeadlineIsPropagatedBeforeInputAndNeverGrantsExecution)
{
    const auto directory = std::filesystem::temp_directory_path() / ("dcp-plugin-deadline-" + GenerateUuidV4());
    test::ScopeExit removeFiles([&] { std::filesystem::remove_all(directory); });
    storage::FileStoreOptions fileOptions;
    fileOptions.directory = directory;
    fileOptions.minFreeSize = 0;
    auto files = std::make_shared<storage::FileStore>(fileOptions);
    struct DeadlineCase
    {
        const char* name;
        std::optional<std::uint64_t> remaining;
        int delayMs;
        bool expand;
        ExecutionCode code;
    };
    const std::array<DeadlineCase, 5> cases{{
        {"短期限包含插件握手耗时", 1000, 200, false, ExecutionCode::kSucceeded},
        {"原期限不得扩大", std::nullopt, 30, false, ExecutionCode::kSucceeded},
        {"零期限拒绝", 0, 0, false, ExecutionCode::kUnavailable},
        {"扩大期限拒绝", std::nullopt, 0, true, ExecutionCode::kUnavailable},
        {"合法期限已由插件往返耗尽", 10, 100, false, ExecutionCode::kTimeout},
    }};
    for (const auto& scenario : cases) {
        SCOPED_TRACE(scenario.name);
        TaskStream source(TaskStreamOptions{files});
        const auto endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        NativeNode node(GenerateUuidV4(), endpoint);
        DeadlineReplyPlugin plugin(scenario.expand);
        plugin.acceptedRemaining = scenario.remaining;
        plugin.echoDeadline = !scenario.remaining;
        plugin.delayMs = scenario.delayMs;
        plugin.expansion = 1000;
        brpc::Server server;
        test::ScopeExit drain([&] {
            source.Close();
            node.rpc.CloseStreams();
            plugin.relay.Close();
            server.Stop(0);
            server.Join();
            test::RequireTestDrain(source.WaitDrained(3s), "插件期限来源流");
            test::RequireTestDrain(node.rpc.WaitStreamsDrained(3s), "插件期限节点中转流");
            test::RequireTestDrain(plugin.relay.WaitDrained(3s), "插件期限应答流");
            EXPECT_TRUE(node.tasks.Stop());
        });
        ASSERT_EQ(server.AddService(&plugin, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
        const auto pluginEndpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
        const auto instanceId = GenerateUuidV4();
        const auto definition = test::TestDescriptor();
        ASSERT_TRUE(dcp::test::RegisterPlugin(
                        node.directory,
                        test::EnabledRegistration(PluginInstanceAdvertisement{
                            instanceId, pluginEndpoint, "握手期限应答实例", test::EnableAllOperations(definition)
                        })
        )
                        .IsSuccess());
        auto invocation = test::TestInvocation("{}");
        const auto taskId = GenerateUuidV4();
        invocation.assignment.binding = {taskId, taskId, node.control, node.id, instanceId};
        const auto originalDeadline = std::chrono::steady_clock::now() + 3s;
        TaskStreamContract contract;
        contract.request = {
            invocation.assignment.requestId, 2U, definition.publishedLimits.maxInputBytes,
            definition.publishedLimits.maxResultBytes, originalDeadline
        };
        contract.selection = invocation.assignment.selection;
        contract.pluginInstanceId = instanceId;
        contract.inputEncoding = PayloadEncoding::kProtobuf;
        contract.outputEncoding = PayloadEncoding::kProtobuf;
        brpc::Channel channel;
        brpc::ChannelOptions channelOptions;
        channelOptions.max_retry = 0;
        channelOptions.timeout_ms = 3000;
        ASSERT_EQ(channel.Init(endpoint.c_str(), &channelOptions), 0);
        brpc::Controller controller;
        controller.set_timeout_ms(3000);
        controller.set_max_retry(0);
        controller.set_backup_request_ms(-1);
        TaskStreamSourceCallbacks callbacks;
        callbacks.complete = [](TaskOutcome) {};
        auto session = source.Create(controller, contract, std::move(invocation.input), std::move(callbacks));
        ASSERT_TRUE(session);
        dcp::task::TaskAssignment request;
        protocol::WriteAssignment(invocation.assignment, originalDeadline, &request);
        dcp::task::BoundTaskResponse response;
        channel.CallMethod(
            dcp::node::NodeExecutionService::descriptor()->FindMethodByName("PublishTask"), &controller, &request,
            &response, nullptr
        );
        ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
        if (scenario.code == ExecutionCode::kSucceeded) {
            ASSERT_TRUE(response.has_remaining_timeout());
            EXPECT_FALSE(response.has_error());
            EXPECT_GT(response.remaining_timeout(), 0U);
            EXPECT_LE(response.remaining_timeout(), request.remaining_timeout());
            EXPECT_LE(response.remaining_timeout(), plugin.requestedTimeout.load());
            if (scenario.remaining) {
                const auto latestRemaining =
                    std::chrono::milliseconds(*scenario.remaining) - std::chrono::milliseconds(scenario.delayMs) + 50ms;
                EXPECT_LE(response.remaining_timeout(), static_cast<std::uint64_t>(latestRemaining.count()));
            }
        } else {
            EXPECT_FALSE(response.has_remaining_timeout());
            ASSERT_TRUE(response.has_error());
            execution_contract::ExecutionFailure failure;
            std::string message;
            ASSERT_TRUE(protocol::ReadExecutionError(response.error(), failure, message));
            EXPECT_EQ(failure.code, scenario.code);
            EXPECT_EQ(failure.fact, execution_contract::ExecutionFact::kNotStarted);
        }
        // 来源只建立握手；完整输入尚未发送，不允许领取执行权或重发插件任务。
        EXPECT_EQ(plugin.calls.load(), 1);
        EXPECT_EQ(node.tasks.CaptureDeliverySnapshot().executionClaimed, 0U);
        // 协议故障撤销本次准确实例；合法缩短和单纯耗时到期不构成插件失联。
        const bool remainsRegistered = scenario.code != ExecutionCode::kUnavailable;
        EXPECT_EQ(node.plugins.IsCurrent({pluginEndpoint, instanceId}), remainsRegistered);
        drain.Run();
        EXPECT_EQ(source.Snapshot().sessions, 0U);
        EXPECT_EQ(node.tasks.ActiveTaskCount(), 0U);
        EXPECT_EQ(files->UsedSize(), 0U);
    }
}

class ExecutionInstanceTest : public ::testing::TestWithParam<bool>
{
};
TEST_P(ExecutionInstanceTest, ReusedWorkerAndPluginPortsCannotExecuteStaleTargets)
{
    const auto filesDirectory = std::filesystem::temp_directory_path() / ("dcp-instance-" + GenerateUuidV4());
    storage::FileStoreOptions filesOptions;
    filesOptions.directory = filesDirectory / "source";
    filesOptions.minFreeSize = 0;
    auto files = std::make_shared<storage::FileStore>(filesOptions);
    TaskStream streams(TaskStreamOptions{files});
    NodeExecutionClient client;
    const auto nodeEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    const auto pluginEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    const auto oldNodeId = GenerateUuidV4();
    auto node = std::make_unique<NativeNode>(oldNodeId, nodeEndpoint);
    auto descriptor = test::TestDescriptor();
    std::atomic<int> calls{0};
    const auto host = [&](const PluginAdvertisement& definition) {
        plugin::PluginProcessOptions options;
        options.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
        options.managedMemoryBytes = 1536ULL * 1024 * 1024;
        options.endpoint = pluginEndpoint;
        options.platformEndpoint = nodeEndpoint;
        options.instanceName = "端口复用测试";
        options.heartbeatInterval = 20ms;
        options.executionTimeout = 0ms;
        options.payloadDirectory = filesDirectory / "plugin";
        return std::make_unique<plugin::PluginHostApp>(options, [definition, &calls](std::string&) {
            return std::make_unique<CountingPlugin>(definition, calls);
        });
    };
    const auto waitForRegistration = [&](const std::string& instanceId) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (std::chrono::steady_clock::now() < deadline) {
            if (node->plugins.IsCurrent({pluginEndpoint, instanceId})) {
                return true;
            }
            std::this_thread::sleep_for(10ms);
        }
        ADD_FAILURE() << "新宿主尚未完成主动登记";
        return false;
    };
    const auto publish = [&](const std::string& expectedNode, const std::string& expectedPlugin,
                             const PluginAdvertisement& definition) {
        auto value = test::TestInvocation("{}", definition.contract.release.pluginId);
        value.assignment.selection.release = definition.contract.release;
        const auto root = GenerateUuidV4();
        value.assignment.binding = {root, root, node->control, expectedNode, expectedPlugin};
        auto metadata = test::Assignment(value);

        auto completed = std::make_shared<std::promise<TaskOutcome>>();
        auto result = completed->get_future();
        client.ExecuteTaskAsync(
            {nodeEndpoint, expectedNode, definition.contract.release,
             test::EnableAllOperations(definition).enabledOperations.front(), expectedPlugin},
            BoundExecution{metadata, payload::Payload("{}"), std::chrono::steady_clock::now() + 2s}, streams, {},
            [completed](TaskOutcome outcome) { completed->set_value(std::move(outcome)); }
        );
        EXPECT_EQ(result.wait_for(3s), std::future_status::ready);
        return result.get();
    };
    std::string error;
    auto app = host(descriptor);
    ASSERT_TRUE(app->Start(error)) << error;
    const auto oldStatus = app->Status();
    if (!oldStatus) {
        FAIL() << "原宿主未提供已启动实例";
        return;
    }
    const auto oldPluginId = oldStatus->instanceId;
    ASSERT_TRUE(waitForRegistration(oldPluginId));
    const auto initial = publish(oldNodeId, oldPluginId, descriptor);
    EXPECT_EQ(initial.Code(), ExecutionCode::kSucceeded) << initial.message;
    EXPECT_TRUE(app->Stop());
    app.reset();
    node.reset();
    node = std::make_unique<NativeNode>(GenerateUuidV4(), nodeEndpoint);
    if (!GetParam()) {
        descriptor = test::TestDescriptor("test.other");
    }
    app = host(descriptor);
    ASSERT_TRUE(app->Start(error)) << error;
    const auto newStatus = app->Status();
    if (!newStatus) {
        FAIL() << "新宿主未提供已启动实例";
        return;
    }
    const auto newPluginId = newStatus->instanceId;
    ASSERT_TRUE(waitForRegistration(newPluginId));
    calls = 0;
    EXPECT_NE(newPluginId, oldPluginId);
    const auto wrongNode = publish(oldNodeId, newPluginId, descriptor);
    EXPECT_EQ(wrongNode.Code(), ExecutionCode::kInstanceMismatch) << wrongNode.message;
    const auto stalePlugin = publish(node->id, oldPluginId, test::TestDescriptor());
    EXPECT_EQ(stalePlugin.Code(), ExecutionCode::kNotFound) << stalePlugin.message;
    EXPECT_EQ(calls.load(), 0);
    const auto current = publish(node->id, newPluginId, descriptor);
    EXPECT_EQ(current.Code(), ExecutionCode::kSucceeded) << current.message;
    EXPECT_EQ(calls.load(), 1);
    EXPECT_TRUE(app->Stop());
    app.reset();
    node.reset();
    streams.Close();
    EXPECT_TRUE(streams.WaitDrained(2s));
    std::filesystem::remove_all(filesDirectory);
}
INSTANTIATE_TEST_SUITE_P(SameAndDifferentPluginId, ExecutionInstanceTest, ::testing::Values(true, false));

TEST(ExecutionResultConfirmationTest, StopConfirmsReceivedSuccessWhileExecutorAcknowledgementIsBlocked)
{
    const auto directory = std::filesystem::temp_directory_path() / ("dcp-ack-stop-" + GenerateUuidV4());
    struct Cleanup
    {
        std::filesystem::path directory;
        ~Cleanup() { std::filesystem::remove_all(directory); }
    } cleanup{directory};
    auto gate = std::make_shared<ReceivedAcknowledgementGate>();
    auto acknowledgement = gate->reached.get_future();
    auto terminal = gate->terminal.get_future();
    struct ReleaseOnExit
    {
        std::shared_ptr<ReceivedAcknowledgementGate> gate;
        bool released = false;
        void Release()
        {
            if (!released) {
                gate->release.set_value();
                released = true;
            }
        }
        ~ReleaseOnExit() { Release(); }
    };
    const auto endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    NativeNode node(GenerateUuidV4(), endpoint, gate);
    std::atomic<int> calls{0};
    const auto definition = test::TestDescriptor();
    plugin::PluginProcessOptions process;
    process.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
    process.managedMemoryBytes = 1536ULL * 1024 * 1024;
    process.endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    process.platformEndpoint = endpoint;
    process.instanceName = "确认门控测试";
    process.heartbeatInterval = 20ms;
    process.executionTimeout = 0ms;
    process.payloadDirectory = directory / "plugin";
    plugin::PluginHostApp host(process, [definition, &calls](std::string&) {
        return std::make_unique<CountingPlugin>(definition, calls);
    });
    std::string error;
    ASSERT_TRUE(host.Start(error)) << error;
    const auto status = host.Status();
    if (!status) {
        FAIL() << "确认门控宿主未提供已启动实例";
        return;
    }
    // 宿主自己维护唯一登记会话；观察其就绪，不用第二个客户端再次抢占同一端点。
    const auto registrationDeadline = std::chrono::steady_clock::now() + 1s;
    while (!node.plugins.IsCurrent({process.endpoint, status->instanceId}) &&
           std::chrono::steady_clock::now() < registrationDeadline) {
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_TRUE(node.plugins.IsCurrent({process.endpoint, status->instanceId}));
    storage::FileStoreOptions files;
    files.directory = directory / "source";
    files.minFreeSize = 0;
    TaskStream streams(TaskStreamOptions{std::make_shared<storage::FileStore>(files)});
    NodeExecutionClient client;
    auto invocation = test::TestInvocation("{}");
    const auto taskId = GenerateUuidV4();
    invocation.assignment.binding = {taskId, taskId, node.control, node.id, status->instanceId};
    invocation.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
    std::promise<TaskOutcome> completion;
    auto result = completion.get_future();
    std::atomic<int> completed{0};
    std::future<bool> stopped;
    ReleaseOnExit releaseOnExit{gate};
    client.ExecuteTaskAsync(
        {endpoint, node.id, definition.contract.release,
         test::EnableAllOperations(definition).enabledOperations.front(), status->instanceId},
        std::move(invocation), streams, {},
        [&completion, &completed](TaskOutcome outcome) {
            if (++completed == 1) {
                completion.set_value(std::move(outcome));
            }
        }
    );
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    const auto delivered = result.get();
    ASSERT_TRUE(delivered.IsSucceeded()) << "code=" << static_cast<int>(delivered.Code()) << " " << delivered.message;
    ASSERT_EQ(acknowledgement.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(gate->received.load(), 1);

    // 合法 ACK 已领取唯一完成权；外部观察仍在门控，本跳 250ms 期限不能抢走成功。
    EXPECT_EQ(terminal.wait_for(350ms), std::future_status::timeout);
    // 期限已经发生，保持 ACK 门控时停止；原成功报告仍须按节点接管事实独立确认。
    stopped = std::async(std::launch::async, [&host] { return host.Stop(); });
    const auto stoppedBeforeAck = stopped.wait_for(2s);
    EXPECT_EQ(stoppedBeforeAck, std::future_status::ready);
    releaseOnExit.Release();
    EXPECT_TRUE(stopped.get());
    ASSERT_EQ(terminal.wait_for(1s), std::future_status::ready);
    EXPECT_TRUE(terminal.get().IsSucceeded());
    streams.Close();
    EXPECT_TRUE(streams.WaitDrained(2s));
    EXPECT_TRUE(node.gatedPublication->WaitDrained(2s));
    EXPECT_EQ(completed.load(), 1);
    EXPECT_EQ(calls.load(), 1);
    EXPECT_TRUE(node.tasks.ExecutionStates().empty());
}
TEST(ExecutionResultConfirmationTest, ExecutorClosePreservesTheReceiversInFlightAcknowledgement)
{
    const auto directory = std::filesystem::temp_directory_path() / ("dcp-receiver-ack-" + GenerateUuidV4());
    test::ScopeExit removeFiles([&] { std::filesystem::remove_all(directory); });
    const auto endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    NativeNode node(GenerateUuidV4(), endpoint);
    std::atomic<int> calls{0};
    const auto definition = test::TestDescriptor();
    plugin::PluginProcessOptions options;
    options.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
    options.managedMemoryBytes = 1536ULL * 1024 * 1024;
    options.endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    options.platformEndpoint = endpoint;
    options.instanceName = "接收端确认门控测试";
    options.heartbeatInterval = 20ms;
    options.executionTimeout = 0ms;
    options.payloadDirectory = directory / "plugin";
    plugin::PluginHostApp host(options, [definition, &calls](std::string&) {
        return std::make_unique<CountingPlugin>(definition, calls);
    });
    storage::FileStoreOptions files;
    files.directory = directory / "source";
    files.minFreeSize = 0;
    TaskStream streams(TaskStreamOptions{std::make_shared<storage::FileStore>(files)});
    auto gate = std::make_shared<ReceivedAcknowledgementGate>();
    auto received = gate->reached.get_future();
    auto completed = std::make_shared<std::promise<TaskOutcome>>();
    auto result = completed->get_future();
    auto completions = std::make_shared<std::atomic<int>>(0);
    bool released = false;
    const auto release = [&] {
        if (!released) {
            gate->release.set_value();
            released = true;
        }
    };
    std::future<bool> stopped;
    test::ScopeExit cleanup([&] {
        release();
        streams.Close();
        test::RequireTestDrain(streams.WaitDrained(3s), "门控接收端的真实回调");
        if (stopped.valid()) {
            test::RequireTestDrain(stopped.wait_for(3s) == std::future_status::ready, "等待接收 ACK 的插件停止");
            test::RequireTestDrain(stopped.get(), "等待接收 ACK 的插件资源");
        } else {
            test::RequireTestDrain(host.Stop(), "接收 ACK 门控宿主");
        }
        test::RequireTestDrain(node.rpc.WaitStreamsDrained(3s), "接收 ACK 门控节点的中转流");
    });
    std::string error;
    ASSERT_TRUE(host.Start(error)) << error;
    const auto status = host.Status();
    if (!status.has_value()) {
        FAIL() << "已启动宿主应提供本代实例状态";
    }
    ASSERT_TRUE(node.plugins.IsCurrent({options.endpoint, status->instanceId}));
    auto channel = std::make_shared<brpc::Channel>();
    brpc::ChannelOptions channelOptions;
    channelOptions.max_retry = 0;
    channelOptions.timeout_ms = 3000;
    ASSERT_EQ(channel->Init(endpoint.c_str(), &channelOptions), 0);
    auto invocation = test::TestInvocation("{}");
    const auto taskId = GenerateUuidV4();
    invocation.assignment.binding = {taskId, taskId, node.control, node.id, status->instanceId};
    invocation.deadline = std::chrono::steady_clock::now() + 3s;
    TaskStreamContract contract;
    contract.request = {
        invocation.assignment.requestId, 2U, definition.publishedLimits.maxInputBytes,
        definition.publishedLimits.maxResultBytes, invocation.deadline
    };
    contract.selection = invocation.assignment.selection;
    contract.pluginInstanceId = status->instanceId;
    contract.inputEncoding = PayloadEncoding::kProtobuf;
    contract.outputEncoding = PayloadEncoding::kProtobuf;
    TaskStreamSourceCallbacks callbacks;
    callbacks.resultReceived = [gate](TaskReport report) {
        if (!report.IsSucceeded()) {
            return;
        }
        ++gate->received;
        gate->reached.set_value();
        gate->released.wait();
    };
    callbacks.complete = [completed, completions](TaskOutcome outcome) {
        if (++*completions == 1) {
            completed->set_value(std::move(outcome));
        }
    };
    auto session = streams.Invoke(
        std::move(channel), *dcp::node::NodeExecutionService::descriptor()->FindMethodByName("PublishTask"),
        std::move(invocation), std::move(contract), std::move(callbacks)
    );
    ASSERT_TRUE(session);
    ASSERT_EQ(received.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(
        node.tasks.QueryDelivery(taskId, status->instanceId), NodeExecutionService::TaskDeliveryState::kAuthorized
    );
    const auto shutdown = host.ShutdownSignal();
    stopped = std::async(std::launch::async, [&host] { return host.Stop(); });
    const auto stopStartedBy = std::chrono::steady_clock::now() + 1s;
    while (shutdown->Deadline() == std::chrono::steady_clock::time_point::max() &&
           std::chrono::steady_clock::now() < stopStartedBy) {
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_NE(shutdown->Deadline(), std::chrono::steady_clock::time_point::max());
    EXPECT_EQ(stopped.wait_for(0ms), std::future_status::timeout);
    // 首次停止信号可见即释放，不用固定睡眠耗尽中转只为在途 ACK 保留的有限尾部。
    release();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_TRUE(outcome.IsSucceeded()) << static_cast<int>(outcome.Code()) << " " << outcome.message;
    test::RequireTestDrain(stopped.wait_for(3s) == std::future_status::ready, "恢复接收 ACK 后的插件停止");
    EXPECT_TRUE(stopped.get());
    EXPECT_EQ(completions->load(), 1);
    EXPECT_EQ(calls.load(), 1);
    cleanup.Run();
    EXPECT_TRUE(node.tasks.ExecutionStates().empty());
}
}  // namespace
}  // namespace dcp

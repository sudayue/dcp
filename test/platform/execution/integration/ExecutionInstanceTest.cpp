/** @brief 两级真实端口复用时的发布与订阅实例隔离测试。 */
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "execution/ExecutionControlClient.h"
#include "execution/NodeExecutionRpc.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginInvocationRpc.h"
#include "execution/PluginRegistrationRpc.h"
#include "infra/identity/Uuid.h"
#include "job/NodeExecutionClient.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "support/ExecutionFixture.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginCapabilitiesTestSupport.h"
#include "support/PortUtils.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;
class CountingExecutor final : public plugin::PluginExecutor
{
public:
    explicit CountingExecutor(std::atomic<int>& calls)
        : m_calls(calls)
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
class GatedPublication final : public node::v11::NodeExecutionService
{
    enum class Connection
    {
        kQueued,
        kConnecting,
        kConnected,
        kClosed
    };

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
        google::protobuf::RpcController* controller, const node::v11::WorkerProbeRequest* request,
        node::v11::WorkerProbeResponse* response, google::protobuf::Closure* done
    ) override
    {
        m_control.WorkerProbe(controller, request, response, done);
    }
    void PublishTask(
        google::protobuf::RpcController* raw, const task::v11::TaskAssignment* request,
        task::v11::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard completion(done);
        std::string error;
        auto metadata = protocol::v11::ReadAssignment(*request, 1024 * 1024, error);
        if (!metadata) {
            raw->SetFailed(error);
            return;
        }

        const auto receivedAt = std::chrono::steady_clock::now();
        // 本跳准入缩短请求期限；与算法自身预算分别表达，领取及握手都使用这个实际期限。
        const auto deadline =
            std::min(receivedAt + std::chrono::milliseconds(request->remaining_timeout()), receivedAt + 250ms);
        auto prepared = m_tasks.PrepareTask(*metadata, deadline);
        if (const auto* failure = std::get_if<TaskReport>(&prepared)) {
            raw->SetFailed(failure->message);
            return;
        }
        auto task = std::get<std::shared_ptr<dcp::NodeExecutionService::Task>>(std::move(prepared));
        const auto* operation =
            FindPluginOperation(task->Target().descriptor.operations, metadata->selection.operation);
        if (!operation) {
            ADD_FAILURE() << "门控发布没有冻结的操作合同";
            raw->SetFailed("门控发布没有冻结的操作合同");
            return;
        }
        TaskStreamContract contract{
            {metadata->requestId, metadata->inputSize, 1024 * 1024, metadata->maxResultSize, task->Deadline()},
            metadata->selection,
            PayloadEncoding::kProtobuf,
            operation->outputEncoding,
            task->Target().instanceId
        };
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
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_taskId = metadata->binding.taskId;
            m_pluginId = metadata->binding.pluginInstanceId;
            m_session = session;
            m_taskDeadline = deadline;
        }
        if (!m_tasks.PublishTask(task, [this] { ClosePublication(); })) {
            ClosePublication();
            raw->SetFailed("门控发布未进入待领取状态");
            return;
        }
        std::unique_lock<std::mutex> lock(m_mutex);
        const bool finished = m_changed.wait_until(lock, deadline, [this] {
            return m_connection == Connection::kConnected || m_connection == Connection::kClosed;
        });
        if (!finished || m_connection != Connection::kConnected) {
            lock.unlock();
            ClosePublication();
            m_tasks.CancelExecution(metadata->binding.taskId, ExecutionCode::kNotDispatched);
            raw->SetFailed("门控发布等待输入连接超时");
            return;
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) {
            lock.unlock();
            session->Cancel();
            m_tasks.CancelExecution(metadata->binding.taskId, ExecutionCode::kTimeout);
            raw->SetFailed("门控发布握手结束时本跳期限已到");
            return;
        }
        response->set_remaining_timeout(static_cast<std::uint64_t>(remaining));
    }
    std::optional<std::chrono::steady_clock::time_point> ConnectInput(
        const std::string& taskId, const std::string& pluginId, brpc::Controller& controller
    )
    {
        std::shared_ptr<TaskRelay::Session> session;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (taskId != m_taskId || pluginId != m_pluginId || m_connection != Connection::kQueued) {
                return std::nullopt;
            }
            m_connection = Connection::kConnecting;
            session = m_session;
        }
        // 与正式 NodeExecutionRpc 一样，连接前领取唯一输入权，使 ClaimExecution 看到 Receiving。
        bool connected = false;
        try {
            connected = session && m_tasks.ConnectTask(taskId, pluginId) && session->AcceptConsumer(controller) &&
                        session->ConfirmHandshake();
        } catch (...) {
            ADD_FAILURE() << "门控输入连接发生异常";
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_connection == Connection::kConnecting) {
                m_connection = connected ? Connection::kConnected : Connection::kClosed;
            }
            connected = m_connection == Connection::kConnected;
            m_changed.notify_all();
        }
        if (!connected) {
            if (session) {
                session->Cancel();
            }
            m_tasks.CancelExecution(taskId, ExecutionCode::kNotDispatched);
        }
        if (connected) {
            return m_taskDeadline;
        }
        return std::nullopt;
    }
    void Close()
    {
        ClosePublication();
        m_relay.Close();
    }
    bool WaitDrained(std::chrono::milliseconds timeout) { return m_relay.WaitDrained(timeout); }

private:
    void ClosePublication()
    {
        std::shared_ptr<TaskRelay::Session> closing;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_connection == Connection::kClosed || m_connection == Connection::kConnected) {
                return;
            }
            m_connection = Connection::kClosed;
            closing = m_session;
            m_changed.notify_all();
        }
        if (closing) {
            closing->Cancel();
        }
    }
    dcp::NodeExecutionService& m_tasks;
    NodeExecutionRpc& m_control;
    std::shared_ptr<ReceivedAcknowledgementGate> m_gate;
    TaskRelay m_relay;
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::shared_ptr<TaskRelay::Session> m_session;
    std::string m_taskId;
    std::string m_pluginId;
    std::chrono::steady_clock::time_point m_taskDeadline;
    Connection m_connection = Connection::kQueued;
};

class NativeNode
{
public:
    NativeNode(std::string id, const std::string& endpoint, std::shared_ptr<ReceivedAcknowledgementGate> gate = {})
        : id(std::move(id))
        , plugins({}, directory)
        , tasks({}, plugins)
        , registration(plugins)
        , rpc(tasks, this->id)
        , invocation(
              tasks, this->id, 1024 * 1024, {}, {},
              [this](const auto& task, const auto& instance, auto& controller) {
                  if (gatedPublication) {
                      return gatedPublication->ConnectInput(task, instance, controller);
                  }
                  return rpc.ConnectInput(task, instance, controller);
              }
          )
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
                    static_cast<execution::v11::ExecutionControlService*>(&rpc), brpc::SERVER_DOESNT_OWN_SERVICE
                ),
                0
            );
        } else {
            EXPECT_TRUE(rpc.RegisterServices(server));
        }
        EXPECT_TRUE(invocation.RegisterServices(server));
        EXPECT_EQ(server.Start(endpoint.c_str(), nullptr), 0);
        rpc.SetReady(true);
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
    NodeExecutionRpc rpc;
    PluginInvocationRpc invocation;
    std::unique_ptr<GatedPublication> gatedPublication;
    brpc::Server server;
};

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
    const auto host = [&](const PluginDefinition& definition) {
        plugin::PluginProcessOptions options;
        options.listenEndpoint = pluginEndpoint;
        options.advertiseEndpoint = pluginEndpoint;
        options.platformEndpoint = nodeEndpoint;
        options.instanceName = "端口复用测试";
        options.heartbeatInterval = 20ms;
        options.executionTimeout = 0ms;
        options.payloadDirectory = filesDirectory / "plugin";
        return std::make_unique<plugin::PluginHostApp>(options, [definition, &calls](std::string&) {
            return plugin::LoadedPlugin{test::Definition(definition), std::make_unique<CountingExecutor>(calls)};
        });
    };
    const auto waitForSubscription = [&](const std::string& instanceId) {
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
                             const PluginDefinition& definition) {
        auto value = test::TestInvocation("{}", definition.release.pluginId);
        value.assignment.selection.release = definition.release;
        const auto root = GenerateUuidV4();
        value.assignment.binding = {root, root, node->control, expectedNode, expectedPlugin};
        auto metadata = test::Assignment(value);

        auto completed = std::make_shared<std::promise<TaskOutcome>>();
        auto result = completed->get_future();
        client.ExecuteTaskAsync(
            {nodeEndpoint, expectedNode, definition, expectedPlugin, pluginEndpoint}, metadata,
            payload::Payload(std::string("{}")), std::chrono::steady_clock::now() + 2s, streams, {},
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
    ASSERT_TRUE(waitForSubscription(oldPluginId));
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
    ASSERT_TRUE(waitForSubscription(newPluginId));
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
    process.listenEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    process.advertiseEndpoint = process.listenEndpoint;
    process.platformEndpoint = endpoint;
    process.instanceName = "确认门控测试";
    process.heartbeatInterval = 20ms;
    process.executionTimeout = 0ms;
    process.payloadDirectory = directory / "plugin";
    plugin::PluginHostApp host(process, [definition, &calls](std::string&) {
        return plugin::LoadedPlugin{definition, std::make_unique<CountingExecutor>(calls)};
    });
    std::string error;
    ASSERT_TRUE(host.Start(error)) << error;
    const auto status = host.Status();
    if (!status) {
        FAIL() << "确认门控宿主未提供已启动实例";
        return;
    }
    const PluginRegistrationClientOptions registration{endpoint, 1000};
    const auto registered =
        PreparePluginRegistration(
            registration,
            {status->instanceId, process.advertiseEndpoint, status->instanceName, {definition, status->policy}}
        ).registerPlugin();
    ASSERT_TRUE(registered.accepted) << registered.message;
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
        {endpoint, node.id, definition, status->instanceId, process.advertiseEndpoint}, test::Assignment(invocation),
        payload::Payload("{}"), std::chrono::steady_clock::now() + 2s, streams, {},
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

    // 节点已记录完整接管，Executor 尚未收到 ACK。本跳流期限触发真实后续失败元数据。
    const auto failedTail = terminal.wait_for(1500ms);
    EXPECT_EQ(failedTail, std::future_status::ready);
    if (failedTail == std::future_status::ready) {
        EXPECT_FALSE(terminal.get().IsSucceeded());
    }
    // 期限/失败帧已经发生，保持 ACK 门控时停止；原成功报告仍须按节点接管事实确认。
    stopped = std::async(std::launch::async, [&host] { return host.Stop(); });
    const auto stoppedBeforeAck = stopped.wait_for(2s);
    EXPECT_EQ(stoppedBeforeAck, std::future_status::ready);
    releaseOnExit.Release();
    EXPECT_TRUE(stopped.get());
    streams.Close();
    EXPECT_TRUE(streams.WaitDrained(2s));
    EXPECT_TRUE(node.gatedPublication->WaitDrained(2s));
    EXPECT_EQ(completed.load(), 1);
    EXPECT_EQ(calls.load(), 1);
    EXPECT_TRUE(node.tasks.ExecutionStates().empty());
}
}  // namespace
}  // namespace dcp

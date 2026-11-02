#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <google/protobuf/descriptor.pb.h>
#include <gtest/gtest.h>

#include "contracts/PluginRegistration.h"
#include "dcp/ProtocolVersion.h"
#include "execution/ExecutionPublication.h"
#include "execution/NodeExecutionRpc.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginInvocationRpc.h"
#include "execution/PluginRegistrationRpc.h"
#include "infra/identity/Uuid.h"
#include "node/NodeService.h"
#include "plugins/framework/delivery/PluginTaskRpcBinding.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/PluginRegistrationTestSupport.h"
#include "support/RootCallTestSupport.h"
#include "support/ScopeExit.h"
#include "task/TaskControlRpc.h"
#include "task/TaskCoordinator.h"
#include "task/TaskPublication.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskExecution.h"
#include "transport/TaskInvocationClient.h"

namespace dcp {
namespace {
std::optional<execution_contract::ExecutionOutcome> Claim(
    NodeExecutionService& tasks, const execution_contract::ExecutionAssignment& assignment
)
{
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    return tasks.ClaimExecution(
        {assignment.binding.taskId, assignment.binding.pluginInstanceId, assignment.binding.nodeInstanceId}, deadline
    );
}

using namespace std::chrono_literals;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

class PluginInvocationRpcTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_descriptor.publishedLimits = test::kTestPublishedLimits;
        m_descriptor.contract.release.pluginId = "test.workflow";
        m_descriptor.displayName = "子调用边界测试";
        m_descriptor.contract.release.version = "1.0.0";
        m_descriptor.contract.operations = {
            {"run", execution_contract::PayloadEncoding::kJson, execution_contract::PayloadEncoding::kJson}
        };
        ASSERT_TRUE(m_plugins.Start());
        ASSERT_TRUE(dcp::test::RegisterPlugin(
                        m_directory, test::EnabledRegistration(PluginInstanceAdvertisement{
                                         m_pluginId, "127.0.0.1:9999", "测试", test::EnableAllOperations(m_descriptor)
                                     })
        )
                        .IsSuccess());
        m_tasks.ConfigureTasks(
            m_nodeId, [this] { return m_controlId; },
            [](const execution_contract::ExecutionAssignment&, auto&) -> std::optional<ExecutionOutcome> {
                return std::nullopt;
            }
        );
        ASSERT_TRUE(m_tasks.Start());
        m_taskId = GenerateUuidV4();
        auto invocation = Invocation();
        invocation.assignment.binding.taskId = m_taskId;
        invocation.assignment.binding.rootTaskId = m_taskId;
        invocation.assignment.binding.nodeInstanceId = m_nodeId;
        invocation.assignment.binding.controlInstanceId = m_controlId;
        invocation.assignment.binding.pluginInstanceId = m_pluginId;
        m_metadata = test::Assignment(invocation);
        auto prepared =
            m_tasks.PrepareTask(m_metadata, invocation.input.ByteSize(), std::chrono::steady_clock::now() + 10s);
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(prepared));
        m_parentTask = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(prepared));
        ASSERT_TRUE(m_tasks.BeginDelivery(m_parentTask));

        ASSERT_FALSE(Claim(m_tasks, m_metadata));
    }
    void TearDown() override
    {
        m_tasks.CancelExecution(m_taskId, ExecutionCode::kCancelled);
        m_parentTask.reset();
        // 测试父状态没有算法线程；显式提供真实退出，取消投递不能替代它。
        EXPECT_TRUE(m_tasks.ReportExecutionState({m_taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}));
        EXPECT_TRUE(m_tasks.Stop());
        m_plugins.Stop();
    }
    dcp::BoundExecution Invocation()
    {
        dcp::BoundExecution invocation;
        invocation.assignment.selection.release = {
            m_descriptor.contract.release.pluginId, m_descriptor.contract.release.version
        };
        invocation.assignment.requestId = GenerateUuidV4();
        invocation.assignment.selectedOutputEncoding = PayloadEncoding::kJson;
        invocation.assignment.selection.operation = "run";
        invocation.input = payload::Payload(std::string{});

        invocation.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
        return invocation;
    }
    dcp::TaskStreamChildRequest ChildMetadata() const
    {
        TaskStreamChildRequest child;
        child.request = {GenerateUuidV4(), 0, 1024, 0, std::chrono::steady_clock::now() + 2s};
        child.operation = {m_descriptor.contract.release.pluginId, "run"};
        child.caller = {m_taskId, m_pluginId, m_nodeId};
        child.controlInstanceId = m_controlId;
        return child;
    }
    TaskOutcome InvokeStream(
        PluginInvocationRpc::PrepareChildStream prepare, std::function<void(dcp::TaskStreamChildRequest&)> change = {},
        const std::string& callerInstanceId = {}
    )
    {
        const auto directory = std::filesystem::temp_directory_path() / ("dcp-child-stream-" + GenerateUuidV4());
        storage::FileStoreOptions options;
        options.directory = directory;
        options.minFreeSize = 0;
        auto files = std::make_shared<storage::FileStore>(options);
        TaskStream streams(TaskStreamOptions{files});
        PluginInvocationRpc service(m_tasks, m_nodeId, 1024, {}, std::move(prepare));
        brpc::Server server;
        std::unique_ptr<TaskInvocationClient> client;
        test::ScopeExit cleanup([&] {
            if (client) {
                client->Close();
            }
            streams.Close();
            service.CloseStreams();
            server.Stop(0);
            server.Join();
            if (client) {
                test::RequireTestDrain(client->WaitDrained(2s), "子调用协议测试客户端");
            }
            test::RequireTestDrain(streams.WaitDrained(2s), "子调用协议测试来源流");
            test::RequireTestDrain(service.WaitStreamsDrained(2s), "子调用协议测试中转流");
            std::filesystem::remove_all(directory);
        });
        if (!service.RegisterServices(server) || server.Start("127.0.0.1:0", nullptr) != 0) {
            ADD_FAILURE() << "子调用协议测试服务无法启动";
            return TaskOutcome::Failed(ExecutionCode::kInternal, "测试服务启动失败");
        }
        client = std::make_unique<TaskInvocationClient>(
            "127.0.0.1:" + std::to_string(server.listen_address().port), plugin::BindPluginTaskRpc(),
            callerInstanceId.empty() ? m_pluginId : callerInstanceId, 2000
        );
        auto metadata = ChildMetadata();
        if (change) {
            change(metadata);
        }
        auto completed = std::make_shared<std::promise<TaskOutcome>>();
        auto result = completed->get_future();
        auto callbacks = std::make_shared<std::atomic<int>>(0);
        client->InvokeTaskAsync(
            std::move(metadata), payload::Payload(std::string{}), streams, {},
            [completed, callbacks](TaskOutcome outcome) {
                if (++*callbacks == 1) {
                    completed->set_value(std::move(outcome));
                }
            }
        );
        const auto ready = result.wait_for(3s);
        EXPECT_EQ(ready, std::future_status::ready);
        if (ready != std::future_status::ready) {
            return TaskOutcome::Failed(ExecutionCode::kTimeout, "子调用协议测试未收到完成通知");
        }
        auto outcome = result.get();
        cleanup.Run();
        EXPECT_EQ(callbacks->load(), 1);
        return outcome;
    }
    PluginAdvertisement m_descriptor;
    std::string m_nodeId = GenerateUuidV4();
    std::string m_controlId = GenerateUuidV4();
    std::string m_pluginId = GenerateUuidV4();
    std::string m_taskId;
    execution_contract::ExecutionAssignment m_metadata;
    std::shared_ptr<NodeExecutionService::Task> m_parentTask;
    PluginDirectory m_directory;
    PluginService m_plugins{{}, m_directory};
    NodeExecutionService m_tasks{{64}, m_plugins};
};

TEST_F(PluginInvocationRpcTest, ExecutionScopeCanBeClaimedOnlyOnce)
{
    auto first = m_metadata;
    EXPECT_TRUE(Claim(m_tasks, first));
    auto duplicate = m_metadata;
    EXPECT_TRUE(Claim(m_tasks, duplicate));
}

TEST_F(PluginInvocationRpcTest, StreamPreparationExceptionCompletesTheZeroByteCallerOnce)
{
    const auto outcome = InvokeStream([](auto) -> std::variant<TaskRelay::Dispatch, TaskReport> {
        throw std::runtime_error("准备子调用异常");
    });
    EXPECT_EQ(outcome.Code(), ExecutionCode::kInternal);
    EXPECT_TRUE(outcome.WasNotStarted());
}

TEST_F(PluginInvocationRpcTest, WrongCallerInstanceOrTaskCannotReachStreamPreparation)
{
    std::atomic<int> calls{0};
    const auto prepare = [&calls](auto) -> std::variant<TaskRelay::Dispatch, TaskReport> {
        ++calls;
        return TaskReport::Failed(ExecutionCode::kInternal, "不应到达准备端口");
    };
    // 正式客户端固定自己的来源身份，伪造实例须从客户端身份发起，不能修改会被覆盖的元数据。
    auto wrongInstance = InvokeStream(prepare, {}, GenerateUuidV4());
    EXPECT_EQ(wrongInstance.Code(), ExecutionCode::kInstanceMismatch) << wrongInstance.message;
    EXPECT_TRUE(wrongInstance.WasNotStarted()) << wrongInstance.message;
    EXPECT_EQ(calls, 0) << wrongInstance.message;
    auto wrongTask = InvokeStream(prepare, [](auto& metadata) { metadata.caller.taskId = GenerateUuidV4(); });
    EXPECT_EQ(wrongTask.Code(), ExecutionCode::kInvalidArgument) << wrongTask.message;
    EXPECT_TRUE(wrongTask.WasNotStarted()) << wrongTask.message;
    EXPECT_EQ(calls, 0) << wrongTask.message;
}

TEST_F(PluginInvocationRpcTest, InlineStreamRejectionThenExceptionCannotCompleteTwice)
{
    std::atomic<int> relayReports{0};
    auto outcome = InvokeStream([&](TaskStreamChildRequest child) -> std::variant<TaskRelay::Dispatch, TaskReport> {
        TaskRelay::Dispatch dispatch;
        dispatch.contract = std::move(child);
        dispatch.callbacks.complete = [&](TaskReport) { ++relayReports; };
        dispatch.open = [](TaskRelay::Session& session) -> std::variant<TaskStreamContract, TaskReport> {
            session.RejectHandshake(TaskReport::Failed(ExecutionCode::kUnavailable, "准备关闭中转"));
            throw std::runtime_error("完成后发起尾部异常");
        };
        return dispatch;
    });
    EXPECT_FALSE(outcome.IsSucceeded());
    EXPECT_LE(relayReports, 1);
}

TEST_F(PluginInvocationRpcTest, InvalidReferenceCannotClaimExecution)
{
    const std::vector<std::function<void(dcp::task::TaskReference&)>> changes{
        [](auto& request) { request.clear_task_id(); },
        [](auto& request) { request.set_task_id("非法任务标识"); },
        [](auto& request) { request.set_task_id(GenerateUuidV4()); },
        [](auto& request) { request.clear_plugin_instance_id(); },
        [](auto& request) { request.set_plugin_instance_id("非法插件实例"); },
        [](auto& request) { request.set_plugin_instance_id(GenerateUuidV4()); },
        [](auto& request) { request.clear_expected_node_instance_id(); },
        [](auto& request) { request.set_expected_node_instance_id("非法节点实例"); },
        [](auto& request) { request.set_expected_node_instance_id(GenerateUuidV4()); },
    };
    PluginInvocationRpc service(m_tasks, m_nodeId, 1024);
    for (const auto& change : changes) {
        dcp::task::TaskReference request;
        request.set_task_id(m_taskId);
        request.set_plugin_instance_id(m_pluginId);
        request.set_expected_node_instance_id(m_nodeId);
        change(request);
        dcp::task::BoundTaskResponse response;
        brpc::Controller controller;
        service.ClaimExecution(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed());
        ASSERT_TRUE(response.has_error());
        if (request.task_id().empty() || request.plugin_instance_id().empty() ||
            request.expected_node_instance_id().empty()) {
            EXPECT_EQ(response.error().code(), dcp::execution::ExecutionError::INVALID_ARGUMENT);
        } else {
            EXPECT_EQ(response.error().code(), dcp::execution::ExecutionError::INSTANCE_MISMATCH);
        }
        EXPECT_EQ(m_tasks.QueryDelivery(m_taskId, m_pluginId), NodeExecutionService::TaskDeliveryState::kAuthorized);
    }
    dcp::task::BoundTaskResponse missing;
    service.ClaimExecution(nullptr, nullptr, &missing, nullptr);
    ASSERT_TRUE(missing.has_error());
    EXPECT_EQ(missing.error().code(), dcp::execution::ExecutionError::INVALID_ARGUMENT);
}

TEST_F(PluginInvocationRpcTest, RetiredV12ServiceCannotReachTaskCommands)
{
    PluginInvocationRpc service(m_tasks, m_nodeId, 1024);
    brpc::Server server;
    ASSERT_TRUE(service.RegisterServices(server));
    ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
    google::protobuf::DescriptorPool descriptors(google::protobuf::DescriptorPool::generated_pool());
    google::protobuf::FileDescriptorProto retired;
    retired.set_name("retired_task_test.proto");
    retired.set_package("dcp.task.v12");
    retired.set_syntax("proto3");
    retired.add_dependency("task_execution.proto");
    auto* method = retired.add_service();
    method->set_name("PluginTaskService");
    auto* claim = method->add_method();
    claim->set_name("ClaimExecution");
    claim->set_input_type("." + std::string(dcp::task::TaskReference::descriptor()->full_name()));
    claim->set_output_type("." + std::string(dcp::task::BoundTaskResponse::descriptor()->full_name()));
    const auto* file = descriptors.BuildFile(retired);
    ASSERT_NE(file, nullptr);
    brpc::Channel channel;
    ASSERT_EQ(channel.Init(("127.0.0.1:" + std::to_string(server.listen_address().port)).c_str(), nullptr), 0);
    dcp::task::TaskReference request;
    request.set_task_id(m_taskId);
    request.set_plugin_instance_id(m_pluginId);
    request.set_expected_node_instance_id(m_nodeId);
    dcp::task::BoundTaskResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(1000);
    controller.set_max_retry(0);
    channel.CallMethod(file->service(0)->method(0), &controller, &request, &response, nullptr);
    EXPECT_TRUE(controller.Failed());
    EXPECT_FALSE(response.has_remaining_timeout());
    EXPECT_EQ(m_tasks.QueryDelivery(m_taskId, m_pluginId), NodeExecutionService::TaskDeliveryState::kAuthorized);
    server.Stop(0);
    server.Join();
}

TEST_F(PluginInvocationRpcTest, ReportFromAnotherPluginCannotChangeKnownTask)
{
    PluginInvocationRpc service(m_tasks, m_nodeId, 1024);
    dcp::execution::ExecutionStateReport request;
    request.set_expected_instance_id(m_nodeId);
    protocol::WriteExecutionState(
        {m_taskId, execution_contract::ExecutionPhase::kReturned, {}, {}, {}}, request.mutable_state()
    );
    auto& reports = static_cast<dcp::execution::ExecutionReportService&>(service);
    for (const auto& reporter : {std::string{}, std::string("非法报告实例"), GenerateUuidV4()}) {
        request.set_reporter_instance_id(reporter);
        dcp::execution::ExecutionControlResponse response;
        reports.ReportExecutionState(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
        const auto unchanged = m_tasks.QueryExecutionState(m_taskId);
        ASSERT_TRUE(unchanged);
        if (!unchanged) {
            return;
        }
        EXPECT_EQ(unchanged->phase, execution_contract::ExecutionPhase::kAccepted);
    }
    request.set_reporter_instance_id(m_pluginId);
    request.mutable_state()->set_progress_stage("invalid");
    request.mutable_state()->set_progress_completed(2);
    request.mutable_state()->set_progress_total(1);
    dcp::execution::ExecutionControlResponse response;
    reports.ReportExecutionState(nullptr, &request, &response, nullptr);
    EXPECT_FALSE(response.accepted());
    request.mutable_state()->clear_progress_stage();
    request.mutable_state()->clear_progress_completed();
    request.mutable_state()->clear_progress_total();
    reports.ReportExecutionState(nullptr, &request, &response, nullptr);
    EXPECT_TRUE(response.accepted());
    const auto returned = m_tasks.QueryExecutionState(m_taskId);
    ASSERT_TRUE(returned);
    if (!returned) {
        return;
    }
    EXPECT_EQ(returned->phase, execution_contract::ExecutionPhase::kReturned);
}

TEST(TaskMonitorTest, SlowQueriesVisitRecordsBeyondFirstBatchAndRetryStop)
{
    PluginDirectory directory;
    const auto pluginId = GenerateUuidV4();
    PluginAdvertisement descriptor;
    descriptor.publishedLimits = {1, 64, 64 * 1024 * 1024, 16 * 1024 * 1024, 64 * 1024 * 1024};
    descriptor.contract.release.pluginId = "test.monitor";
    descriptor.displayName = "退出收敛测试";
    descriptor.contract.release.version = "1.0.0";
    descriptor.publishedLimits.maxQueuedTasks = 128;
    descriptor.contract.operations = {{"run", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    ASSERT_TRUE(dcp::test::RegisterPlugin(
                    directory, test::EnabledRegistration(PluginInstanceAdvertisement{
                                   pluginId, "127.0.0.1:9998", "测试", test::EnableAllOperations(descriptor)
                               })
    )
                    .IsSuccess());
    std::vector<std::shared_ptr<NodeExecutionService::Task>> calls;
    PluginService plugins({}, directory);
    ASSERT_TRUE(plugins.Start());
    NodeExecutionService tasks({128}, plugins);
    const auto nodeId = GenerateUuidV4();
    const auto controlId = GenerateUuidV4();
    tasks.ConfigureTasks(
        nodeId, [controlId] { return controlId; },
        [](const execution_contract::ExecutionAssignment&, auto&) -> std::optional<ExecutionOutcome> {
            return std::nullopt;
        }
    );
    std::atomic<bool> drain{false};
    std::atomic<int> cancellations{0};
    std::mutex mutex;
    std::set<std::string> observed;
    tasks.ConfigureLifecycle(
        [&](const node_execution::RuntimeToken&, const std::string& taskId) {
            std::this_thread::sleep_for(2ms);
            {
                std::lock_guard<std::mutex> lock(mutex);
                observed.insert(taskId);
            }
            return std::optional<execution_contract::ExecutionState>{
                {taskId,
                 drain ? execution_contract::ExecutionPhase::kDrained : execution_contract::ExecutionPhase::kAccepted,
                 {},
                 {},
                 {}}
            };
        },
        [&](const node_execution::RuntimeToken&, const std::string&, ExecutionCode) { return ++cancellations > 1; },
        [](const execution_contract::ExecutionState&, const std::string&) { return true; }
    );
    ASSERT_TRUE(tasks.Start());
    for (std::size_t index = 0; index < 65; ++index) {
        const auto rootId = GenerateUuidV4();
        dcp::BoundExecution invocation;
        invocation.assignment.selection.release = {
            descriptor.contract.release.pluginId, descriptor.contract.release.version
        };
        invocation.assignment.requestId = GenerateUuidV4();
        invocation.assignment.selectedOutputEncoding = PayloadEncoding::kJson;
        invocation.assignment.selection.operation = "run";
        invocation.input = payload::Payload(std::string{});
        invocation.assignment.binding.taskId = std::string{rootId};
        invocation.assignment.binding.pluginInstanceId = pluginId;
        invocation.assignment.binding.rootTaskId = rootId;
        invocation.assignment.binding.controlInstanceId = controlId;
        invocation.assignment.binding.nodeInstanceId = nodeId;
        auto metadata = test::Assignment(invocation);
        auto prepared =
            tasks.PrepareTask(metadata, invocation.input.ByteSize(), node_execution::TimePoint::clock::now() + 10s);
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(prepared));
        auto task = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(prepared));
        ASSERT_TRUE(tasks.BeginDelivery(task));

        ASSERT_FALSE(Claim(tasks, metadata));
        calls.push_back(std::move(task));
    }
    EXPECT_EQ(calls.size(), 65U);
    tasks.Close();
    const auto deadline = node_execution::TimePoint::clock::now() + 2s;
    std::size_t visited = 0;
    while (node_execution::TimePoint::clock::now() < deadline) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            visited = observed.size();
        }
        if (visited == 65 && cancellations.load() > 65) {
            break;
        }
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_EQ(visited, 65U);
    EXPECT_GT(cancellations.load(), 65);
    for (auto& task : calls) {
        task->Complete(TaskReport::Failed(ExecutionCode::kStopping, "测试执行已退出"));
        const auto taskId = task->Metadata().binding.taskId;
        EXPECT_TRUE(tasks.ReportExecutionState(
            {taskId, execution_contract::ExecutionPhase::kDrained, ExecutionCode::kStopping, {}, {}}, pluginId
        ));
        task.reset();
    }
    drain = true;
    EXPECT_TRUE(tasks.Stop());
    plugins.Stop();
}

TEST_F(PluginInvocationRpcTest, ExistingReferencesUseExactLookupAndInstanceComparison)
{
    PluginInvocationRpc delivery(m_tasks, m_nodeId, 1024);
    dcp::task::QueryTaskDeliveryRequest request;
    request.set_task_id(m_taskId);
    request.set_plugin_instance_id(m_pluginId);
    request.set_expected_node_instance_id(m_nodeId);
    dcp::task::QueryTaskDeliveryResponse response;
    delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
    ASSERT_TRUE(response.has_state());
    EXPECT_EQ(response.state(), dcp::task::AUTHORIZED);
    for (const auto& taskId : {std::string{}, std::string("非法任务标识"), GenerateUuidV4()}) {
        request.set_task_id(taskId);
        response.Clear();
        delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
        if (taskId.empty()) {
            ASSERT_TRUE(response.has_error());
            EXPECT_EQ(response.error().code(), dcp::execution::ExecutionError::INVALID_ARGUMENT);
            continue;
        }
        ASSERT_TRUE(response.has_state());
        EXPECT_EQ(response.state(), dcp::task::UNKNOWN);
    }
    request.set_task_id(m_taskId);
    for (const auto& pluginId : {std::string{}, std::string("非法插件实例"), GenerateUuidV4()}) {
        request.set_plugin_instance_id(pluginId);
        response.Clear();
        delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
        if (pluginId.empty()) {
            ASSERT_TRUE(response.has_error());
            EXPECT_EQ(response.error().code(), dcp::execution::ExecutionError::INVALID_ARGUMENT);
            continue;
        }
        ASSERT_TRUE(response.has_state());
        EXPECT_EQ(response.state(), dcp::task::UNKNOWN);
    }
    request.set_plugin_instance_id(m_pluginId);
    for (const auto& nodeId : {std::string{}, std::string("非法节点实例"), GenerateUuidV4()}) {
        request.set_expected_node_instance_id(nodeId);
        response.Clear();
        delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
        ASSERT_TRUE(response.has_error());
        if (nodeId.empty()) {
            EXPECT_EQ(response.error().code(), dcp::execution::ExecutionError::INVALID_ARGUMENT);
        } else {
            EXPECT_EQ(response.error().code(), dcp::execution::ExecutionError::INSTANCE_MISMATCH);
        }
        EXPECT_EQ(response.error().fact(), dcp::execution::ExecutionError::MAY_CONTINUE);
    }
    response.Clear();
    delivery.QueryTaskDelivery(nullptr, nullptr, &response, nullptr);
    EXPECT_EQ(response.error().code(), dcp::execution::ExecutionError::INVALID_ARGUMENT);

    ExecutionPublication publication(m_tasks);
    NodeExecutionRpc state(m_tasks, publication, m_nodeId, 1024);
    dcp::execution::QueryExecutionStateRequest stateRequest;
    stateRequest.set_task_id(m_taskId);
    stateRequest.set_expected_instance_id(m_nodeId);
    dcp::execution::ExecutionStateResponse stateResponse;
    state.QueryExecutionState(nullptr, &stateRequest, &stateResponse, nullptr);
    EXPECT_TRUE(stateResponse.has_state());
    for (const auto& nodeId : {std::string{}, std::string("非法节点实例"), GenerateUuidV4()}) {
        stateRequest.set_expected_instance_id(nodeId);
        stateResponse.Clear();
        state.QueryExecutionState(nullptr, &stateRequest, &stateResponse, nullptr);
        ASSERT_TRUE(stateResponse.has_error());
        if (nodeId.empty()) {
            EXPECT_EQ(stateResponse.error().code(), dcp::execution::ExecutionError::INVALID_ARGUMENT);
        } else {
            EXPECT_EQ(stateResponse.error().code(), dcp::execution::ExecutionError::INSTANCE_MISMATCH);
        }
    }
    stateRequest.set_expected_instance_id(m_nodeId);
    for (const auto& taskId : {std::string{}, std::string("非法任务标识"), GenerateUuidV4()}) {
        stateRequest.set_task_id(taskId);
        stateResponse.Clear();
        state.QueryExecutionState(nullptr, &stateRequest, &stateResponse, nullptr);
        if (taskId.empty()) {
            ASSERT_TRUE(stateResponse.has_error());
            EXPECT_EQ(stateResponse.error().code(), dcp::execution::ExecutionError::INVALID_ARGUMENT);
            continue;
        }
        EXPECT_TRUE(stateResponse.has_unknown());
        EXPECT_TRUE(stateResponse.unknown());
    }
    stateResponse.Clear();
    state.QueryExecutionState(nullptr, nullptr, &stateResponse, nullptr);
    EXPECT_EQ(stateResponse.error().code(), dcp::execution::ExecutionError::INVALID_ARGUMENT);
    EXPECT_EQ(m_tasks.QueryDelivery(m_taskId, m_pluginId), NodeExecutionService::TaskDeliveryState::kAuthorized);
}

TEST_F(PluginInvocationRpcTest, NodeCancellationRejectsUnknownReferencesAndUnsupportedReasons)
{
    ExecutionPublication publication(m_tasks);
    NodeExecutionRpc service(m_tasks, publication, m_nodeId, 1024);
    dcp::execution::CancelExecutionRequest request;
    request.set_expected_instance_id(m_nodeId);
    request.set_reason(dcp::execution::ExecutionError::CANCELLED);
    for (const auto& taskId : {std::string{}, std::string("非法任务标识"), GenerateUuidV4()}) {
        request.set_task_id(taskId);
        dcp::execution::ExecutionControlResponse response;
        service.CancelExecution(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
    }
    request.set_task_id(m_taskId);
    for (const auto& nodeId : {std::string{}, std::string("非法节点实例"), GenerateUuidV4()}) {
        request.set_expected_instance_id(nodeId);
        dcp::execution::ExecutionControlResponse response;
        service.CancelExecution(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
    }
    request.set_expected_instance_id(m_nodeId);
    for (const auto reason :
         {dcp::execution::ExecutionError::SUCCEEDED, dcp::execution::ExecutionError::EXECUTION_FAILED}) {
        request.set_reason(reason);
        dcp::execution::ExecutionControlResponse response;
        service.CancelExecution(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
    }
    const auto* reasonField = request.GetDescriptor()->FindFieldByName("reason");
    ASSERT_NE(reasonField, nullptr);
    request.GetReflection()->SetEnumValue(&request, reasonField, 999);
    dcp::execution::ExecutionControlResponse unknownReason;
    service.CancelExecution(nullptr, &request, &unknownReason, nullptr);
    EXPECT_FALSE(unknownReason.accepted());
    const auto unchanged = m_tasks.QueryExecutionState(m_taskId);
    ASSERT_TRUE(unchanged);
    if (!unchanged) {
        return;
    }
    EXPECT_EQ(unchanged->phase, execution_contract::ExecutionPhase::kAccepted);
    EXPECT_FALSE(unchanged->stopReason);
    EXPECT_EQ(m_tasks.QueryDelivery(m_taskId, m_pluginId), NodeExecutionService::TaskDeliveryState::kAuthorized);
}

TEST_F(PluginInvocationRpcTest, WrongResultReferenceCannotConfirmOrChangeAuthorizedTask)
{
    PluginInvocationRpc service(m_tasks, m_nodeId, 1024);
    const std::vector<std::function<void(dcp::task::ReportTaskResultRequest&)>> changes{
        [](auto& request) { request.clear_task_id(); },
        [](auto& request) { request.set_task_id("非法任务标识"); },
        [](auto& request) { request.set_task_id(GenerateUuidV4()); },
        [](auto& request) { request.clear_plugin_instance_id(); },
        [](auto& request) { request.set_plugin_instance_id("非法插件实例"); },
        [](auto& request) { request.set_plugin_instance_id(GenerateUuidV4()); },
        [](auto& request) { request.set_expected_node_instance_id("非法节点实例"); },
        [](auto& request) { request.set_expected_node_instance_id(GenerateUuidV4()); },
    };
    for (const auto& change : changes) {
        dcp::task::ReportTaskResultRequest request;
        request.set_task_id(m_taskId);
        request.set_plugin_instance_id(m_pluginId);
        request.set_expected_node_instance_id(m_nodeId);
        protocol::WriteTaskReport(
            m_metadata.requestId, TaskReport::Failed(ExecutionCode::kExecutionFailed, "没有对应结果"),
            request.mutable_outcome()
        );
        change(request);
        dcp::execution::ExecutionControlResponse response;
        service.ReportTaskResult(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
        EXPECT_EQ(m_tasks.QueryDelivery(m_taskId, m_pluginId), NodeExecutionService::TaskDeliveryState::kAuthorized);
    }
}

TEST_F(PluginInvocationRpcTest, MalformedResultReportCannotConfirmDeliveredRemoteFailure)
{
    PluginInvocationRpc service(m_tasks, m_nodeId, 1024);
    const auto report = TaskReport::Failed(ExecutionCode::kExecutionFailed, "算法报告失败", "原诊断", 17);
    m_parentTask->RecordDelivery(report);
    m_parentTask->Complete(report);
    dcp::task::ReportTaskResultRequest original;
    original.set_task_id(m_taskId);
    original.set_plugin_instance_id(m_pluginId);
    original.set_expected_node_instance_id(m_nodeId);
    protocol::WriteTaskReport(m_metadata.requestId, report, original.mutable_outcome());

    const std::vector<std::function<void(dcp::task::DeliveryOutcome&)>> corruptions{
        [](auto& outcome) { outcome.clear_request_id(); }, [](auto& outcome) { outcome.set_request_id("其他请求"); },
        [](auto& outcome) { outcome.mutable_error()->set_code(dcp::execution::ExecutionError::SUCCEEDED); }
    };
    for (const auto& corrupt : corruptions) {
        auto request = original;
        corrupt(*request.mutable_outcome());
        dcp::execution::ExecutionControlResponse response;
        service.ReportTaskResult(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
        EXPECT_EQ(
            m_tasks.QueryDelivery(m_taskId, m_pluginId), NodeExecutionService::TaskDeliveryState::kResultReceived
        );
    }

    dcp::execution::ExecutionControlResponse confirmed;
    service.ReportTaskResult(nullptr, &original, &confirmed, nullptr);
    EXPECT_TRUE(confirmed.accepted());
    dcp::execution::ExecutionControlResponse repeated;
    service.ReportTaskResult(nullptr, &original, &repeated, nullptr);
    EXPECT_TRUE(repeated.accepted());
    const auto state = m_tasks.QueryExecutionState(m_taskId);
    if (!state) {
        FAIL() << "结果报告后缺少任务执行状态";
    }
    EXPECT_EQ(state->terminalCode, ExecutionCode::kExecutionFailed);
}

TEST_F(PluginInvocationRpcTest, InvalidChildCancellationIdsNeverReachBusinessPort)
{
    int cancellations = 0;
    PluginInvocationRpc service(m_tasks, m_nodeId, 1024, [&](const std::string&, const std::string&) {
        ++cancellations;
        return true;
    });
    dcp::workflow::CancelChildRequest request;
    request.set_caller_task_id(m_taskId);
    request.set_requester_instance_id(m_pluginId);
    request.set_caller_plugin_instance_id(m_pluginId);
    request.set_expected_instance_id(m_nodeId);
    for (const auto& id : std::vector<std::string>{"", std::string(129, 'a')}) {
        request.set_child_request_id(id);
        dcp::execution::ExecutionControlResponse response;
        static_cast<dcp::workflow::WorkflowService&>(service).CancelChild(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
    }
    EXPECT_EQ(cancellations, 0);
    request.set_child_request_id("valid-child");
    for (const auto& id : std::vector<std::string>{"", "非法实例", GenerateUuidV4()}) {
        request.set_requester_instance_id(id);
        dcp::execution::ExecutionControlResponse rejected;
        static_cast<dcp::workflow::WorkflowService&>(service).CancelChild(nullptr, &request, &rejected, nullptr);
        EXPECT_FALSE(rejected.accepted());
    }
    request.set_requester_instance_id(m_pluginId);
    for (const auto& id : std::vector<std::string>{"", "非法任务", GenerateUuidV4()}) {
        request.set_caller_task_id(id);
        dcp::execution::ExecutionControlResponse rejected;
        static_cast<dcp::workflow::WorkflowService&>(service).CancelChild(nullptr, &request, &rejected, nullptr);
        EXPECT_FALSE(rejected.accepted());
    }
    request.set_caller_task_id(m_taskId);
    EXPECT_EQ(cancellations, 0);
    dcp::execution::ExecutionControlResponse response;
    static_cast<dcp::workflow::WorkflowService&>(service).CancelChild(nullptr, &request, &response, nullptr);
    EXPECT_TRUE(response.accepted());
    EXPECT_EQ(cancellations, 1);
    for (const auto& id : std::vector<std::string>{"has space", std::string("a\0b", 3), "关联编号"}) {
        request.set_child_request_id(id);
        response.Clear();
        static_cast<dcp::workflow::WorkflowService&>(service).CancelChild(nullptr, &request, &response, nullptr);
        EXPECT_TRUE(response.accepted());
    }
    EXPECT_EQ(cancellations, 4);
}

TEST(TaskControlRpcTest, EmptyOrWrongReportAndCancellationSourcesCannotBypassTaskBinding)
{
    storage::FileStoreOptions fileOptions;
    fileOptions.directory = std::filesystem::temp_directory_path() / ("dcp-control-reference-" + GenerateUuidV4());
    fileOptions.minFreeSize = 0;
    test::ScopeExit removeFiles([directory = fileOptions.directory] { std::filesystem::remove_all(directory); });
    auto files = std::make_shared<storage::FileStore>(fileOptions);
    const auto controlId = GenerateUuidV4();
    const auto nodeId = GenerateUuidV4();
    const auto pluginId = GenerateUuidV4();
    const auto rootId = GenerateUuidV4();
    const std::string endpoint = "127.0.0.1:9510";
    const auto definition = test::MakePublication(
        {"test.control", "1.0"}, "控制引用测试", {{"parent", PayloadEncoding::kJson, PayloadEncoding::kJson}}
    );
    NodeService nodes;
    ASSERT_TRUE(nodes.Start());
    ASSERT_TRUE(nodes.RegisterNode(endpoint, nodeId, 1).accepted);
    ASSERT_TRUE(
        nodes
            .ApplyReleaseReport(
                {{endpoint, nodeId}, {{pluginId, endpoint, "测试实例", test::AdvertisePublication(definition)}}, 1}
            )
            .accepted
    );
    TaskDone executionDone;
    TaskCoordinator tasks(
        controlId, nodes,
        [&](const NodeDispatchTarget&, BoundExecution, const TaskPayloadReceiverFactory&, TaskDone done) {
            executionDone = std::move(done);
        }
    );
    TaskPublication publication(nodes, TaskPublicationOptions{{endpoint, nodeId}, TaskStreamOptions{files}, {}});
    publication.BindCoordinator(tasks);
    test::ScopeExit cleanup([&] {
        tasks.Close();
        if (executionDone) {
            auto done = std::move(executionDone);
            done(TaskOutcome::Failed(ExecutionCode::kCancelled, "结束控制引用测试"));
        }
        tasks.FinishRoot(rootId);
        nodes.Stop();
    });
    PreparedRootCall root;
    root.requestId = GenerateUuidV4();
    root.selected.selection = {definition.contract.release, "parent"};
    root.selected.maxResultSize = 1024;
    root.deadline = std::chrono::steady_clock::now() + 10s;
    const auto prepared = test::PrepareRootCall(nodes, root, root.deadline);
    const RootTaskAdmission admission{
        prepared.requestId, prepared.selected, prepared.deadline, prepared.inputData.size()
    };
    ASSERT_FALSE(tasks.AdmitRoot(rootId, admission));
    payload::Payload input(std::string{});
    ASSERT_TRUE(tasks.TryExecuteRoot(rootId, input, {{}, [](TaskOutcome) {}, {}}));
    ASSERT_TRUE(executionDone);
    TaskControlRpc service(tasks, publication, controlId, 1024);
    auto& reports = static_cast<dcp::execution::ExecutionReportService&>(service);
    dcp::execution::ExecutionStateReport report;
    report.set_expected_instance_id(controlId);
    protocol::WriteExecutionState(
        {rootId,
         execution_contract::ExecutionPhase::kAccepted,
         {},
         {},
         execution_contract::ExecutionProgress{"working", 1, 2, 1}},
        report.mutable_state()
    );
    for (const auto& reporter : {std::string{}, std::string("非法报告实例"), GenerateUuidV4()}) {
        report.set_reporter_instance_id(reporter);
        dcp::execution::ExecutionControlResponse response;
        reports.ReportExecutionState(nullptr, &report, &response, nullptr);
        EXPECT_FALSE(response.accepted());
        EXPECT_FALSE(tasks.RootProgress(rootId));
    }
    report.set_reporter_instance_id(nodeId);
    dcp::execution::ExecutionControlResponse accepted;
    reports.ReportExecutionState(nullptr, &report, &accepted, nullptr);
    EXPECT_TRUE(accepted.accepted());
    const auto progress = tasks.RootProgress(rootId);
    ASSERT_TRUE(progress);
    if (!progress) {
        return;
    }
    EXPECT_EQ(progress->stage, "working");

    dcp::workflow::CancelChildRequest request;
    request.set_caller_task_id(rootId);
    request.set_child_request_id("cancelled-child");
    request.set_requester_instance_id(nodeId);
    request.set_caller_plugin_instance_id(pluginId);
    request.set_expected_instance_id(controlId);
    auto& cancellations = static_cast<dcp::workflow::WorkflowService&>(service);
    for (const auto& requester : {std::string{}, std::string("非法请求实例"), GenerateUuidV4()}) {
        request.set_requester_instance_id(requester);
        dcp::execution::ExecutionControlResponse response;
        cancellations.CancelChild(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
    }
    request.set_requester_instance_id(nodeId);
    for (const auto& caller : {std::string{}, std::string("非法任务标识"), GenerateUuidV4()}) {
        request.set_caller_task_id(caller);
        dcp::execution::ExecutionControlResponse response;
        cancellations.CancelChild(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
    }
    request.set_caller_task_id(rootId);
    request.set_caller_plugin_instance_id(GenerateUuidV4());
    dcp::execution::ExecutionControlResponse wrongPlugin;
    cancellations.CancelChild(nullptr, &request, &wrongPlugin, nullptr);
    EXPECT_FALSE(wrongPlugin.accepted());
    request.set_caller_plugin_instance_id(pluginId);
    accepted.Clear();
    cancellations.CancelChild(nullptr, &request, &accepted, nullptr);
    EXPECT_TRUE(accepted.accepted());
    const auto finalProgress = tasks.RootProgress(rootId);
    ASSERT_TRUE(finalProgress);
    if (!finalProgress) {
        return;
    }
    EXPECT_EQ(finalProgress->stage, "working");
}

TEST_F(PluginInvocationRpcTest, RegistrationVersionMismatchNeverChangesDirectory)
{
    PluginRegistrationRpc service(m_plugins);
    dcp::common::RegisterPluginRequest request;
    protocol::WriteInstanceAdvertisement(
        {GenerateUuidV4(), "192.0.2.2:9200", "版本测试", test::EnableAllOperations(m_descriptor)},
        request.mutable_instance()
    );
    const auto initialCount = m_plugins.InstanceAdvertisements()->size();
    for (const auto version : {0U, protocol::kRpcVersion - 1, protocol::kRpcVersion + 1}) {
        request.set_protocol_version(version);
        dcp::common::RegisterPluginResponse response;
        service.RegisterPlugin(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.success());
        EXPECT_EQ(response.protocol_version(), protocol::kRpcVersion);
        EXPECT_NE(response.message().find("版本不匹配"), std::string::npos);
        EXPECT_EQ(m_plugins.InstanceAdvertisements()->size(), initialCount);
    }
    request.set_protocol_version(protocol::kRpcVersion);
    dcp::common::BeginPluginRegistrationRequest begin;
    begin.set_protocol_version(protocol::kRpcVersion);
    begin.set_endpoint(request.instance().endpoint());
    begin.set_instance_id(request.instance().instance_id());
    begin.set_attempt_id(GenerateUuidV4());
    dcp::common::BeginPluginRegistrationResponse opened;
    service.BeginPluginRegistration(nullptr, &begin, &opened, nullptr);
    ASSERT_TRUE(opened.success()) << opened.message();
    request.set_session_id(opened.session_id());
    dcp::common::RegisterPluginResponse response;
    service.RegisterPlugin(nullptr, &request, &response, nullptr);
    ASSERT_TRUE(response.success()) << response.message();
    const auto instances = m_plugins.InstanceAdvertisements();
    const auto registeredInstanceId = instances->back().instanceId;
    // 错误版本不能以同端点的新实例取代已登记实例。
    request.set_protocol_version(protocol::kRpcVersion + 1);
    request.mutable_instance()->set_instance_id(GenerateUuidV4());
    service.RegisterPlugin(nullptr, &request, &response, nullptr);
    EXPECT_FALSE(response.success());
    EXPECT_EQ(m_plugins.InstanceAdvertisements()->size(), initialCount + 1);
    EXPECT_EQ(m_plugins.InstanceAdvertisements()->back().instanceId, registeredInstanceId);
}

TEST_F(PluginInvocationRpcTest, RegistrationRejectsInvalidAdvertisementsBeforeUpdatingDirectory)
{
    PluginRegistrationRpc service(m_plugins);
    dcp::common::RegisterPluginRequest valid;
    valid.set_protocol_version(protocol::kRpcVersion);
    protocol::WriteInstanceAdvertisement(
        {GenerateUuidV4(), "192.0.2.2:9200", "登记测试", test::EnableAllOperations(m_descriptor)},
        valid.mutable_instance()
    );
    const auto initialCount = m_plugins.InstanceAdvertisements()->size();
    dcp::common::BeginPluginRegistrationRequest begin;
    begin.set_protocol_version(protocol::kRpcVersion);
    begin.set_endpoint(valid.instance().endpoint());
    begin.set_instance_id(valid.instance().instance_id());
    begin.set_attempt_id(GenerateUuidV4());
    dcp::common::BeginPluginRegistrationResponse opened;
    service.BeginPluginRegistration(nullptr, &begin, &opened, nullptr);
    ASSERT_TRUE(opened.success()) << opened.message();
    valid.set_session_id(opened.session_id());
    const std::vector<std::function<void(dcp::common::PluginInstanceAdvertisement&)>> changes{
        [](auto& request) { request.clear_plugin(); }, [](auto& request) { request.set_instance_id("invalid"); },
        [](auto& request) { request.set_endpoint("invalid"); },
        [](auto& request) { request.set_instance_name("has\nnewline"); },
        [](auto& request) { request.mutable_plugin()->mutable_enabled_operations(0)->set_operation("not.enabled"); }
    };
    for (const auto& change : changes) {
        auto request = valid;
        change(*request.mutable_instance());
        dcp::common::RegisterPluginResponse response;
        service.RegisterPlugin(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.success());
        EXPECT_EQ(m_plugins.InstanceAdvertisements()->size(), initialCount);
    }
    service.SetAllowedEndpointHosts({"192.0.2.1"});
    dcp::common::RegisterPluginResponse denied;
    service.RegisterPlugin(nullptr, &valid, &denied, nullptr);
    EXPECT_FALSE(denied.success());
    EXPECT_EQ(m_plugins.InstanceAdvertisements()->size(), initialCount);
    service.SetAllowedEndpointHosts({});
    dcp::common::RegisterPluginResponse accepted;
    service.RegisterPlugin(nullptr, &valid, &accepted, nullptr);
    EXPECT_TRUE(accepted.success()) << accepted.message();
    EXPECT_EQ(m_plugins.InstanceAdvertisements()->size(), initialCount + 1);
}

TEST_F(PluginInvocationRpcTest, RegistrationSessionCannotBeCreatedByOldCommitOrClosedByOldToken)
{
    PluginRegistrationRpc service(m_plugins);
    const auto initialCount = m_plugins.InstanceAdvertisements()->size();
    dcp::common::RegisterPluginRequest commit;
    commit.set_protocol_version(protocol::kRpcVersion);
    protocol::WriteInstanceAdvertisement(
        {GenerateUuidV4(), "192.0.2.8:9200", "会话测试", test::EnableAllOperations(m_descriptor)},
        commit.mutable_instance()
    );
    commit.set_session_id(GenerateUuidV4());
    dcp::common::RegisterPluginResponse rejected;
    service.RegisterPlugin(nullptr, &commit, &rejected, nullptr);
    EXPECT_FALSE(rejected.success());
    EXPECT_EQ(m_plugins.InstanceAdvertisements()->size(), initialCount);

    dcp::common::BeginPluginRegistrationRequest begin;
    begin.set_protocol_version(protocol::kRpcVersion);
    begin.set_endpoint(commit.instance().endpoint());
    begin.set_instance_id(commit.instance().instance_id());
    begin.set_attempt_id(GenerateUuidV4());
    dcp::common::BeginPluginRegistrationResponse first;
    service.BeginPluginRegistration(nullptr, &begin, &first, nullptr);
    ASSERT_TRUE(first.success()) << first.message();
    EXPECT_EQ(m_plugins.InstanceAdvertisements()->size(), initialCount);
    commit.set_session_id(first.session_id());
    dcp::common::RegisterPluginResponse registered;
    service.RegisterPlugin(nullptr, &commit, &registered, nullptr);
    ASSERT_TRUE(registered.success()) << registered.message();
    service.RegisterPlugin(nullptr, &commit, &registered, nullptr);
    EXPECT_TRUE(registered.success());
    EXPECT_EQ(m_plugins.InstanceAdvertisements()->size(), initialCount + 1);

    dcp::common::PluginHeartbeatRequest heartbeat;
    heartbeat.set_endpoint(begin.endpoint());
    heartbeat.set_instance_id(begin.instance_id());
    heartbeat.set_session_id(GenerateUuidV4());
    dcp::common::PluginHeartbeatResponse wrongHeartbeat;
    service.PluginHeartbeat(nullptr, &heartbeat, &wrongHeartbeat, nullptr);
    EXPECT_FALSE(wrongHeartbeat.registered());

    dcp::common::ClosePluginRegistrationRequest close;
    close.set_endpoint(begin.endpoint());
    close.set_instance_id(begin.instance_id());
    close.set_session_id(first.session_id());
    dcp::common::ClosePluginRegistrationResponse closed;
    service.ClosePluginRegistration(nullptr, &close, &closed, nullptr);
    EXPECT_TRUE(closed.closed());
    EXPECT_EQ(m_plugins.InstanceAdvertisements()->size(), initialCount);
    service.RegisterPlugin(nullptr, &commit, &rejected, nullptr);
    EXPECT_FALSE(rejected.success());

    begin.set_instance_id(GenerateUuidV4());
    begin.set_attempt_id(GenerateUuidV4());
    dcp::common::BeginPluginRegistrationResponse second;
    service.BeginPluginRegistration(nullptr, &begin, &second, nullptr);
    ASSERT_TRUE(second.success()) << second.message();
    commit.mutable_instance()->set_instance_id(begin.instance_id());
    commit.set_session_id(second.session_id());
    service.RegisterPlugin(nullptr, &commit, &registered, nullptr);
    ASSERT_TRUE(registered.success()) << registered.message();
    service.ClosePluginRegistration(nullptr, &close, &closed, nullptr);
    EXPECT_FALSE(closed.closed());
    EXPECT_EQ(m_plugins.InstanceAdvertisements()->size(), initialCount + 1);
}

TEST_F(PluginInvocationRpcTest, BeginRegistrationValidatesVersionAndEndpointBeforeIssuingTicket)
{
    PluginRegistrationRpc service(m_plugins);
    dcp::common::BeginPluginRegistrationRequest begin;
    begin.set_endpoint("192.0.2.9:9200");
    begin.set_instance_id(GenerateUuidV4());
    begin.set_attempt_id(GenerateUuidV4());
    for (const auto version : {0U, protocol::kRpcVersion - 1, protocol::kRpcVersion + 1}) {
        begin.set_protocol_version(version);
        dcp::common::BeginPluginRegistrationResponse response;
        service.BeginPluginRegistration(nullptr, &begin, &response, nullptr);
        EXPECT_FALSE(response.success());
        EXPECT_EQ(response.protocol_version(), protocol::kRpcVersion);
        EXPECT_TRUE(response.session_id().empty());
    }
    begin.set_protocol_version(protocol::kRpcVersion);
    service.SetAllowedEndpointHosts({"192.0.2.1"});
    dcp::common::BeginPluginRegistrationResponse denied;
    service.BeginPluginRegistration(nullptr, &begin, &denied, nullptr);
    EXPECT_FALSE(denied.success());
    service.SetAllowedEndpointHosts({});
    begin.set_attempt_id("invalid");
    service.BeginPluginRegistration(nullptr, &begin, &denied, nullptr);
    EXPECT_FALSE(denied.success());
    begin.set_attempt_id(GenerateUuidV4());
    dcp::common::BeginPluginRegistrationResponse accepted;
    service.BeginPluginRegistration(nullptr, &begin, &accepted, nullptr);
    ASSERT_TRUE(accepted.success()) << accepted.message();
    EXPECT_TRUE(IsValidUuid(accepted.session_id()));
}
}  // namespace
}  // namespace dcp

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
        ASSERT_TRUE(m_directory
                        .RegisterPlugin(test::EnabledRegistration(PluginInstanceAdvertisement{
                            m_pluginId, "127.0.0.1:9999", "测试", test::EnableAllOperations(m_descriptor)
                        }))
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

TEST_F(PluginInvocationRpcTest, ActivityRpcPreservesSequenceAndRejectsWrongInstance)
{
    PluginInvocationRpc service(m_tasks, m_nodeId, 1024);
    task::v13::ExecutionActivityRequest request;
    request.mutable_execution()->set_task_id(m_taskId);
    request.mutable_execution()->set_plugin_instance_id(m_pluginId);
    request.mutable_execution()->set_expected_node_instance_id(m_nodeId);
    request.set_sequence(1);
    task::v13::ExecutionActivityResponse response;
    service.AcquireExecutionActivity(nullptr, &request, &response, nullptr);
    ASSERT_TRUE(response.has_state());
    EXPECT_EQ(response.state().phase(), task::v13::ExecutionActivityState::ACQUIRED);
    EXPECT_EQ(response.state().sequence(), 1U);
    response.Clear();
    service.QueryExecutionActivity(nullptr, &request, &response, nullptr);
    ASSERT_TRUE(response.has_state());
    EXPECT_EQ(response.state().phase(), task::v13::ExecutionActivityState::ACQUIRED);
    auto wrong = request;
    wrong.mutable_execution()->set_plugin_instance_id(GenerateUuidV4());
    service.ReleaseExecutionActivity(nullptr, &wrong, &response, nullptr);
    EXPECT_TRUE(response.has_error());
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().activeExecutions, 1U);
    service.ReleaseExecutionActivity(nullptr, &request, &response, nullptr);
    ASSERT_TRUE(response.has_state());
    EXPECT_EQ(response.state().phase(), task::v13::ExecutionActivityState::RELEASED);
    request.set_sequence(2);
    service.AcquireExecutionActivity(nullptr, &request, &response, nullptr);
    ASSERT_TRUE(response.has_state());
    EXPECT_EQ(response.state().sequence(), 2U);
    request.set_sequence(1);
    service.ReleaseExecutionActivity(nullptr, &request, &response, nullptr);
    ASSERT_TRUE(response.has_state());
    EXPECT_EQ(response.state().sequence(), 1U);
    EXPECT_EQ(response.state().phase(), task::v13::ExecutionActivityState::RELEASED);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().activeExecutions, 1U);
    request.set_sequence(2);
    service.ReleaseExecutionActivity(nullptr, &request, &response, nullptr);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().activeExecutions, 0U);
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
    const std::vector<std::function<void(task::v13::TaskReference&)>> changes{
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
        task::v13::TaskReference request;
        request.set_task_id(m_taskId);
        request.set_plugin_instance_id(m_pluginId);
        request.set_expected_node_instance_id(m_nodeId);
        change(request);
        task::v13::BoundTaskResponse response;
        brpc::Controller controller;
        service.ClaimExecution(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed());
        ASSERT_TRUE(response.has_error());
        if (request.task_id().empty() || request.plugin_instance_id().empty() ||
            request.expected_node_instance_id().empty()) {
            EXPECT_EQ(response.error().code(), execution::v13::ExecutionError::INVALID_ARGUMENT);
        } else {
            EXPECT_EQ(response.error().code(), execution::v13::ExecutionError::INSTANCE_MISMATCH);
        }
        EXPECT_EQ(m_tasks.QueryDelivery(m_taskId, m_pluginId), NodeExecutionService::TaskDeliveryState::kAuthorized);
    }
    task::v13::BoundTaskResponse missing;
    service.ClaimExecution(nullptr, nullptr, &missing, nullptr);
    ASSERT_TRUE(missing.has_error());
    EXPECT_EQ(missing.error().code(), execution::v13::ExecutionError::INVALID_ARGUMENT);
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
    claim->set_input_type(".dcp.task.v13.TaskReference");
    claim->set_output_type(".dcp.task.v13.BoundTaskResponse");
    const auto* file = descriptors.BuildFile(retired);
    ASSERT_NE(file, nullptr);
    brpc::Channel channel;
    ASSERT_EQ(channel.Init(("127.0.0.1:" + std::to_string(server.listen_address().port)).c_str(), nullptr), 0);
    task::v13::TaskReference request;
    request.set_task_id(m_taskId);
    request.set_plugin_instance_id(m_pluginId);
    request.set_expected_node_instance_id(m_nodeId);
    task::v13::BoundTaskResponse response;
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
    execution::v13::ExecutionStateReport request;
    request.set_expected_instance_id(m_nodeId);
    protocol::v13::WriteExecutionState(
        {m_taskId, execution_contract::ExecutionPhase::kReturned, {}, {}, {}}, request.mutable_state()
    );
    auto& reports = static_cast<execution::v13::ExecutionReportService&>(service);
    for (const auto& reporter : {std::string{}, std::string("非法报告实例"), GenerateUuidV4()}) {
        request.set_reporter_instance_id(reporter);
        execution::v13::ExecutionControlResponse response;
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
    execution::v13::ExecutionControlResponse response;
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
    ASSERT_TRUE(directory
                    .RegisterPlugin(test::EnabledRegistration(PluginInstanceAdvertisement{
                        pluginId, "127.0.0.1:9998", "测试", test::EnableAllOperations(descriptor)
                    }))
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
    task::v13::QueryTaskDeliveryRequest request;
    request.set_task_id(m_taskId);
    request.set_plugin_instance_id(m_pluginId);
    request.set_expected_node_instance_id(m_nodeId);
    task::v13::QueryTaskDeliveryResponse response;
    delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
    ASSERT_TRUE(response.has_state());
    EXPECT_EQ(response.state(), task::v13::AUTHORIZED);
    for (const auto& taskId : {std::string{}, std::string("非法任务标识"), GenerateUuidV4()}) {
        request.set_task_id(taskId);
        response.Clear();
        delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
        if (taskId.empty()) {
            ASSERT_TRUE(response.has_error());
            EXPECT_EQ(response.error().code(), execution::v13::ExecutionError::INVALID_ARGUMENT);
            continue;
        }
        ASSERT_TRUE(response.has_state());
        EXPECT_EQ(response.state(), task::v13::UNKNOWN);
    }
    request.set_task_id(m_taskId);
    for (const auto& pluginId : {std::string{}, std::string("非法插件实例"), GenerateUuidV4()}) {
        request.set_plugin_instance_id(pluginId);
        response.Clear();
        delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
        if (pluginId.empty()) {
            ASSERT_TRUE(response.has_error());
            EXPECT_EQ(response.error().code(), execution::v13::ExecutionError::INVALID_ARGUMENT);
            continue;
        }
        ASSERT_TRUE(response.has_state());
        EXPECT_EQ(response.state(), task::v13::UNKNOWN);
    }
    request.set_plugin_instance_id(m_pluginId);
    for (const auto& nodeId : {std::string{}, std::string("非法节点实例"), GenerateUuidV4()}) {
        request.set_expected_node_instance_id(nodeId);
        response.Clear();
        delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
        ASSERT_TRUE(response.has_error());
        if (nodeId.empty()) {
            EXPECT_EQ(response.error().code(), execution::v13::ExecutionError::INVALID_ARGUMENT);
        } else {
            EXPECT_EQ(response.error().code(), execution::v13::ExecutionError::INSTANCE_MISMATCH);
        }
        EXPECT_EQ(response.error().fact(), execution::v13::ExecutionError::MAY_CONTINUE);
    }
    response.Clear();
    delivery.QueryTaskDelivery(nullptr, nullptr, &response, nullptr);
    EXPECT_EQ(response.error().code(), execution::v13::ExecutionError::INVALID_ARGUMENT);

    ExecutionPublication publication(m_tasks);
    NodeExecutionRpc state(m_tasks, publication, m_nodeId, 1024);
    execution::v13::QueryExecutionStateRequest stateRequest;
    stateRequest.set_task_id(m_taskId);
    stateRequest.set_expected_instance_id(m_nodeId);
    execution::v13::ExecutionStateResponse stateResponse;
    state.QueryExecutionState(nullptr, &stateRequest, &stateResponse, nullptr);
    EXPECT_TRUE(stateResponse.has_state());
    for (const auto& nodeId : {std::string{}, std::string("非法节点实例"), GenerateUuidV4()}) {
        stateRequest.set_expected_instance_id(nodeId);
        stateResponse.Clear();
        state.QueryExecutionState(nullptr, &stateRequest, &stateResponse, nullptr);
        ASSERT_TRUE(stateResponse.has_error());
        if (nodeId.empty()) {
            EXPECT_EQ(stateResponse.error().code(), execution::v13::ExecutionError::INVALID_ARGUMENT);
        } else {
            EXPECT_EQ(stateResponse.error().code(), execution::v13::ExecutionError::INSTANCE_MISMATCH);
        }
    }
    stateRequest.set_expected_instance_id(m_nodeId);
    for (const auto& taskId : {std::string{}, std::string("非法任务标识"), GenerateUuidV4()}) {
        stateRequest.set_task_id(taskId);
        stateResponse.Clear();
        state.QueryExecutionState(nullptr, &stateRequest, &stateResponse, nullptr);
        if (taskId.empty()) {
            ASSERT_TRUE(stateResponse.has_error());
            EXPECT_EQ(stateResponse.error().code(), execution::v13::ExecutionError::INVALID_ARGUMENT);
            continue;
        }
        EXPECT_TRUE(stateResponse.has_unknown());
        EXPECT_TRUE(stateResponse.unknown());
    }
    stateResponse.Clear();
    state.QueryExecutionState(nullptr, nullptr, &stateResponse, nullptr);
    EXPECT_EQ(stateResponse.error().code(), execution::v13::ExecutionError::INVALID_ARGUMENT);
    EXPECT_EQ(m_tasks.QueryDelivery(m_taskId, m_pluginId), NodeExecutionService::TaskDeliveryState::kAuthorized);
}

TEST_F(PluginInvocationRpcTest, NodeCancellationRejectsUnknownReferencesAndUnsupportedReasons)
{
    ExecutionPublication publication(m_tasks);
    NodeExecutionRpc service(m_tasks, publication, m_nodeId, 1024);
    execution::v13::CancelExecutionRequest request;
    request.set_expected_instance_id(m_nodeId);
    request.set_reason(execution::v13::ExecutionError::CANCELLED);
    for (const auto& taskId : {std::string{}, std::string("非法任务标识"), GenerateUuidV4()}) {
        request.set_task_id(taskId);
        execution::v13::ExecutionControlResponse response;
        service.CancelExecution(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
    }
    request.set_task_id(m_taskId);
    for (const auto& nodeId : {std::string{}, std::string("非法节点实例"), GenerateUuidV4()}) {
        request.set_expected_instance_id(nodeId);
        execution::v13::ExecutionControlResponse response;
        service.CancelExecution(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
    }
    request.set_expected_instance_id(m_nodeId);
    for (const auto reason :
         {execution::v13::ExecutionError::SUCCEEDED, execution::v13::ExecutionError::EXECUTION_FAILED}) {
        request.set_reason(reason);
        execution::v13::ExecutionControlResponse response;
        service.CancelExecution(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
    }
    const auto* reasonField = request.GetDescriptor()->FindFieldByName("reason");
    ASSERT_NE(reasonField, nullptr);
    request.GetReflection()->SetEnumValue(&request, reasonField, 999);
    execution::v13::ExecutionControlResponse unknownReason;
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
    const std::vector<std::function<void(task::v13::ReportTaskResultRequest&)>> changes{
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
        task::v13::ReportTaskResultRequest request;
        request.set_task_id(m_taskId);
        request.set_plugin_instance_id(m_pluginId);
        request.set_expected_node_instance_id(m_nodeId);
        protocol::v13::WriteTaskReport(
            m_metadata.requestId, TaskReport::Failed(ExecutionCode::kExecutionFailed, "没有对应结果"),
            request.mutable_outcome()
        );
        change(request);
        execution::v13::ExecutionControlResponse response;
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
    task::v13::ReportTaskResultRequest original;
    original.set_task_id(m_taskId);
    original.set_plugin_instance_id(m_pluginId);
    original.set_expected_node_instance_id(m_nodeId);
    protocol::v13::WriteTaskReport(m_metadata.requestId, report, original.mutable_outcome());

    const std::vector<std::function<void(task::v13::DeliveryOutcome&)>> corruptions{
        [](auto& outcome) { outcome.clear_request_id(); }, [](auto& outcome) { outcome.set_request_id("其他请求"); },
        [](auto& outcome) { outcome.mutable_error()->set_code(execution::v13::ExecutionError::SUCCEEDED); }
    };
    for (const auto& corrupt : corruptions) {
        auto request = original;
        corrupt(*request.mutable_outcome());
        execution::v13::ExecutionControlResponse response;
        service.ReportTaskResult(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
        EXPECT_EQ(
            m_tasks.QueryDelivery(m_taskId, m_pluginId), NodeExecutionService::TaskDeliveryState::kResultReceived
        );
    }

    execution::v13::ExecutionControlResponse confirmed;
    service.ReportTaskResult(nullptr, &original, &confirmed, nullptr);
    EXPECT_TRUE(confirmed.accepted());
    execution::v13::ExecutionControlResponse repeated;
    service.ReportTaskResult(nullptr, &original, &repeated, nullptr);
    EXPECT_TRUE(repeated.accepted());
    const auto state = m_tasks.QueryExecutionState(m_taskId);
    ASSERT_TRUE(state);
    EXPECT_EQ(state->terminalCode, ExecutionCode::kExecutionFailed);
}

TEST_F(PluginInvocationRpcTest, InvalidChildCancellationIdsNeverReachBusinessPort)
{
    int cancellations = 0;
    PluginInvocationRpc service(m_tasks, m_nodeId, 1024, [&](const std::string&, const std::string&) {
        ++cancellations;
        return true;
    });
    workflow::v13::CancelChildRequest request;
    request.set_caller_task_id(m_taskId);
    request.set_requester_instance_id(m_pluginId);
    request.set_caller_plugin_instance_id(m_pluginId);
    request.set_expected_instance_id(m_nodeId);
    for (const auto& id : std::vector<std::string>{"", std::string(129, 'a')}) {
        request.set_child_request_id(id);
        execution::v13::ExecutionControlResponse response;
        static_cast<workflow::v13::WorkflowService&>(service).CancelChild(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
    }
    EXPECT_EQ(cancellations, 0);
    request.set_child_request_id("valid-child");
    for (const auto& id : std::vector<std::string>{"", "非法实例", GenerateUuidV4()}) {
        request.set_requester_instance_id(id);
        execution::v13::ExecutionControlResponse rejected;
        static_cast<workflow::v13::WorkflowService&>(service).CancelChild(nullptr, &request, &rejected, nullptr);
        EXPECT_FALSE(rejected.accepted());
    }
    request.set_requester_instance_id(m_pluginId);
    for (const auto& id : std::vector<std::string>{"", "非法任务", GenerateUuidV4()}) {
        request.set_caller_task_id(id);
        execution::v13::ExecutionControlResponse rejected;
        static_cast<workflow::v13::WorkflowService&>(service).CancelChild(nullptr, &request, &rejected, nullptr);
        EXPECT_FALSE(rejected.accepted());
    }
    request.set_caller_task_id(m_taskId);
    EXPECT_EQ(cancellations, 0);
    execution::v13::ExecutionControlResponse response;
    static_cast<workflow::v13::WorkflowService&>(service).CancelChild(nullptr, &request, &response, nullptr);
    EXPECT_TRUE(response.accepted());
    EXPECT_EQ(cancellations, 1);
    for (const auto& id : std::vector<std::string>{"has space", std::string("a\0b", 3), "关联编号"}) {
        request.set_child_request_id(id);
        response.Clear();
        static_cast<workflow::v13::WorkflowService&>(service).CancelChild(nullptr, &request, &response, nullptr);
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
    auto& reports = static_cast<execution::v13::ExecutionReportService&>(service);
    execution::v13::ExecutionStateReport report;
    report.set_expected_instance_id(controlId);
    protocol::v13::WriteExecutionState(
        {rootId,
         execution_contract::ExecutionPhase::kAccepted,
         {},
         {},
         execution_contract::ExecutionProgress{"working", 1, 2, 1}},
        report.mutable_state()
    );
    for (const auto& reporter : {std::string{}, std::string("非法报告实例"), GenerateUuidV4()}) {
        report.set_reporter_instance_id(reporter);
        execution::v13::ExecutionControlResponse response;
        reports.ReportExecutionState(nullptr, &report, &response, nullptr);
        EXPECT_FALSE(response.accepted());
        EXPECT_FALSE(tasks.RootProgress(rootId));
    }
    report.set_reporter_instance_id(nodeId);
    execution::v13::ExecutionControlResponse accepted;
    reports.ReportExecutionState(nullptr, &report, &accepted, nullptr);
    EXPECT_TRUE(accepted.accepted());
    const auto progress = tasks.RootProgress(rootId);
    ASSERT_TRUE(progress);
    if (!progress) {
        return;
    }
    EXPECT_EQ(progress->stage, "working");

    workflow::v13::CancelChildRequest request;
    request.set_caller_task_id(rootId);
    request.set_child_request_id("cancelled-child");
    request.set_requester_instance_id(nodeId);
    request.set_caller_plugin_instance_id(pluginId);
    request.set_expected_instance_id(controlId);
    auto& cancellations = static_cast<workflow::v13::WorkflowService&>(service);
    for (const auto& requester : {std::string{}, std::string("非法请求实例"), GenerateUuidV4()}) {
        request.set_requester_instance_id(requester);
        execution::v13::ExecutionControlResponse response;
        cancellations.CancelChild(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
    }
    request.set_requester_instance_id(nodeId);
    for (const auto& caller : {std::string{}, std::string("非法任务标识"), GenerateUuidV4()}) {
        request.set_caller_task_id(caller);
        execution::v13::ExecutionControlResponse response;
        cancellations.CancelChild(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
    }
    request.set_caller_task_id(rootId);
    request.set_caller_plugin_instance_id(GenerateUuidV4());
    execution::v13::ExecutionControlResponse wrongPlugin;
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

TEST_F(PluginInvocationRpcTest, RegistrationRejectsInvalidAdvertisementsBeforeUpdatingDirectory)
{
    PluginRegistrationRpc service(m_plugins);
    common::v13::PluginInstanceAdvertisement valid;
    protocol::v13::WriteInstanceAdvertisement(
        {GenerateUuidV4(), "192.0.2.2:9200", "登记测试", test::EnableAllOperations(m_descriptor)}, &valid
    );
    const auto initialCount = m_plugins.InstanceAdvertisements()->size();
    const std::vector<std::function<void(common::v13::PluginInstanceAdvertisement&)>> changes{
        [](auto& request) { request.clear_plugin(); }, [](auto& request) { request.set_instance_id("invalid"); },
        [](auto& request) { request.set_endpoint("invalid"); },
        [](auto& request) { request.set_instance_name("has\nnewline"); },
        [](auto& request) { request.mutable_plugin()->mutable_enabled_operations(0)->set_operation("not.enabled"); }
    };
    for (const auto& change : changes) {
        auto request = valid;
        change(request);
        common::v13::RegisterPluginResponse response;
        service.RegisterPlugin(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.success());
        EXPECT_EQ(m_plugins.InstanceAdvertisements()->size(), initialCount);
    }
    service.SetAllowedEndpointHosts({"192.0.2.1"});
    common::v13::RegisterPluginResponse denied;
    service.RegisterPlugin(nullptr, &valid, &denied, nullptr);
    EXPECT_FALSE(denied.success());
    EXPECT_EQ(m_plugins.InstanceAdvertisements()->size(), initialCount);
    service.SetAllowedEndpointHosts({});
    common::v13::RegisterPluginResponse accepted;
    service.RegisterPlugin(nullptr, &valid, &accepted, nullptr);
    EXPECT_TRUE(accepted.success()) << accepted.message();
    EXPECT_EQ(m_plugins.InstanceAdvertisements()->size(), initialCount + 1);
}
}  // namespace
}  // namespace dcp

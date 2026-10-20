#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <string>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "execution/NodeExecutionService.h"
#include "execution/PluginInvocationRpc.h"
#include "infra/identity/Uuid.h"
#include "node/NodeService.h"
#include "node_execution_v12.pb.h"
#include "platform/task/TaskTypes.h"
#include "plugins/framework/delivery/PluginTaskRpcBinding.h"
#include "support/NativeTaskTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/PluginRegistrationTestSupport.h"
#include "task/TaskControlRpc.h"
#include "task/TaskControlRpcBinding.h"
#include "task/TaskCoordinator.h"
#include "task/TaskPublication.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskExecution.h"
#include "transport/TaskInvocationClient.h"
#include "transport/TaskStream.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;

class ChildWorker final : public node::v12::NodeExecutionService
{
public:
    explicit ChildWorker(TaskStream& streams)
        : streams(streams)
    {
    }
    void PublishTask(
        google::protobuf::RpcController* raw, const task::v12::TaskAssignment* request,
        task::v12::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard completion(done);
        std::string error;
        const auto metadata = protocol::v12::ReadAssignment(*request, error);
        if (!metadata) {
            raw->SetFailed(error);
            return;
        }
        TaskStreamContract contract;
        contract.request.requestId = metadata->requestId;
        contract.selection = metadata->selection;

        contract.inputEncoding = PayloadEncoding::kProtobuf;
        contract.outputEncoding = PayloadEncoding::kProtobuf;
        contract.pluginInstanceId = metadata->binding.pluginInstanceId;
        contract.request.inputSize =
            TaskStream::ReadInputSize(*static_cast<brpc::Controller*>(raw), capability.maxInputBytes, error);
        if (!contract.request.inputSize) {
            raw->SetFailed(error);
            return;
        }
        contract.request.maxInputSize = capability.maxInputBytes;
        contract.request.maxResultSize = capability.maxResultBytes;
        contract.request.deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(request->remaining_timeout());
        const execution_contract::ExecutionReceipt receipt{
            metadata->selection.release, metadata->selection.operation, metadata->binding.pluginInstanceId
        };
        TaskStreamExecutorCallbacks callbacks;
        callbacks.execute = [this, receipt](TaskRequest input, TaskDone done) {
            ++calls;
            inputWasFile = !input.input.IsMemory();
            done(TaskOutcome::Succeeded(PayloadEncoding::kProtobuf, std::move(input.input), "子结果已回传", receipt));
        };
        auto session = streams.Accept(*static_cast<brpc::Controller*>(raw), std::move(contract), std::move(callbacks));

        if (session) {
            response->set_remaining_timeout(request->remaining_timeout());
        } else {
            response->mutable_error()->set_code(execution::v12::ExecutionError::UNAVAILABLE);
        }
    }
    EnabledOperation capability{
        {"child", PayloadEncoding::kProtobuf, PayloadEncoding::kProtobuf},
        4 * payload::kChunkBytes,
        2 * payload::kChunkBytes
    };
    TaskStream& streams;
    std::atomic<int> calls{0};
    std::atomic<bool> inputWasFile{false};
};

class TaskDeliveryTest : public ::testing::TestWithParam<bool>
{
};
TEST_P(TaskDeliveryTest, ParentNodeRelaysChildUsingItsFixedLimitWithoutTheParentResultCeiling)
{
    const auto directory = std::filesystem::temp_directory_path() / ("dcp-child-delivery-" + GenerateUuidV4());
    struct Cleanup
    {
        std::filesystem::path directory;
        ~Cleanup() { std::filesystem::remove_all(directory); }
    } cleanup{directory};
    storage::FileStoreOptions options;
    options.directory = directory / "caller";
    options.maxTotalSize = 16 * payload::kChunkBytes;
    options.maxFileSize = 4 * payload::kChunkBytes;
    options.minFreeSize = 0;
    auto callerFiles = std::make_shared<storage::FileStore>(options);
    options.directory = directory / "worker";
    auto workerFiles = std::make_shared<storage::FileStore>(options);
    TaskStream callerStreams({callerFiles});
    TaskStream workerStreams({workerFiles});
    ChildWorker worker(workerStreams);
    brpc::Server workerServer;
    ASSERT_EQ(workerServer.AddService(&worker, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(workerServer.Start("127.0.0.1:0", nullptr), 0);
    auto channel = std::make_shared<brpc::Channel>();
    ASSERT_EQ(channel->Init(("127.0.0.1:" + std::to_string(workerServer.listen_address().port)).c_str(), nullptr), 0);

    const auto controlId = GenerateUuidV4();
    const auto nodeId = GenerateUuidV4();
    const auto pluginId = GenerateUuidV4();
    const std::string endpoint = "127.0.0.1:9990";
    constexpr auto schema = execution_contract::PayloadEncoding::kProtobuf;
    const auto definition = test::MakePublication(
        {"test.child", "1.0"}, "子任务交付测试",
        {{"parent", schema, schema, PluginOperationKind::kWorkflow},
         {"child", schema, schema, PluginOperationKind::kCompute}}
    );
    NodeService nodes({});
    ASSERT_TRUE(nodes.Start());
    ASSERT_TRUE(nodes.RegisterNode(endpoint, nodeId, 64).accepted);
    auto advertised = test::AdvertisePublication(definition);
    advertised.enabledOperations.at(0).maxResultBytes = payload::kInlineBytes;
    advertised.enabledOperations.at(1) = worker.capability;
    ASSERT_TRUE(
        nodes.ApplyReleaseReport({{endpoint, nodeId}, {{pluginId, endpoint, "测试实例", advertised}}, 1}).accepted
    );
    dcp::BoundExecution parent;
    execution_contract::ExecutionDone parentDone;
    TaskExecutionPort port;
    port = [&](NodeDispatchTarget, dcp::BoundExecution invocation, TaskPayloadReceiverFactory, TaskDone done) {
        parent = std::move(invocation);
        parentDone = test::TaskResultAdapter(std::move(done));
    };
    TaskCoordinator tasks(controlId, nodes, std::move(port));
    RootTaskAdmission root;
    root.selected.selection.release = definition.contract.release;
    root.requestId = GenerateUuidV4();
    root.selected.selection.operation = "parent";
    root.selected.maxResultSize = 4 * payload::kChunkBytes;
    const auto rootId = GenerateUuidV4();
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    root.selected.releases = nodes.FreezeReleases();
    const auto admission = nodes.CheckAdmission(root.selected.selection, root.inputSize);
    ASSERT_TRUE(std::holds_alternative<PluginOperation>(admission));
    root.selected.operation = std::get<PluginOperation>(admission);
    root.deadline = deadline;
    ASSERT_FALSE(tasks.AdmitRoot(rootId, root));
    payload::Payload rootInput;
    ASSERT_TRUE(tasks.TryExecuteRoot(rootId, rootInput, {{}, [](TaskOutcome) {}, {}}));
    ASSERT_TRUE(parentDone);

    PluginDirectory pluginDirectory;
    PluginService pluginService({}, pluginDirectory);
    ASSERT_TRUE(pluginService.Start());
    ASSERT_TRUE(pluginDirectory
                    .RegisterPlugin(test::EnabledRegistration(
                        PluginInstanceAdvertisement{pluginId, endpoint, "父调用测试", advertised}
                    ))
                    .IsSuccess());
    NodeExecutionService nodeTasks({64}, pluginService);
    nodeTasks.ConfigureTasks(
        nodeId, [controlId] { return controlId; },
        [&tasks](const execution_contract::ExecutionAssignment& metadata, auto& taskDeadline) {
            return tasks.ConfirmTaskBinding(metadata, taskDeadline);
        }
    );
    ASSERT_TRUE(nodeTasks.Start());
    const auto parentMetadata = parent.assignment;
    auto preparedParent = nodeTasks.PrepareTask(parentMetadata, parent.input.ByteSize(), deadline);
    if (const auto* failure = std::get_if<TaskReport>(&preparedParent)) {
        ADD_FAILURE() << failure->message;
    }
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(preparedParent));
    auto parentTask = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(preparedParent));
    ASSERT_TRUE(nodeTasks.BeginDelivery(parentTask));
    auto parentAuthorization = parentMetadata;
    auto claimDeadline = deadline;

    ASSERT_FALSE(nodeTasks.ClaimExecution(
        {parentAuthorization.binding.taskId, parentAuthorization.binding.pluginInstanceId,
         parentAuthorization.binding.nodeInstanceId},
        claimDeadline
    ));

    std::string childTaskId;
    LocalTaskExecutionPorts local;
    local.execute = [](BoundExecution, TaskStream&, TaskPayloadReceiverFactory, TaskDone done) {
        done(TaskOutcome::Failed(execution_contract::ExecutionCode::kInternal, "测试不应重新派发父任务"));
    };
    local.cancel = [](const std::string&, execution_contract::ExecutionCode) { return false; };
    local.relay = [channel, &childTaskId, &advertised](
                      execution_contract::ExecutionAssignment metadata, TaskRelay::Session& relay,
                      TaskStreamContract contract
                  ) -> std::variant<TaskStreamContract, TaskReport> {
        childTaskId = metadata.binding.taskId;
        const auto* capability = advertised.FindOperation("child");
        if (!capability) {
            ADD_FAILURE() << "选中实例缺少冻结的 child 操作配置";
            return TaskReport::Failed(execution_contract::ExecutionCode::kInternal, "测试选择缺少实例配置");
        }
        EXPECT_EQ(capability->maxResultBytes, 2 * payload::kChunkBytes);
        EXPECT_EQ(contract.request.maxResultSize, capability->maxResultBytes);
        EXPECT_GT(contract.request.maxResultSize, payload::kInlineBytes);
        brpc::Controller controller;
        controller.set_timeout_ms(2000);
        if (!relay.Bind(controller)) {
            return TaskReport{
                execution_contract::ExecutionFailure{
                    execution_contract::ExecutionCode::kUnavailable,
                    {},
                    std::nullopt,
                    execution_contract::ExecutionFact::kNotStarted
                },
                "中转已关闭"
            };
        }
        task::v12::TaskAssignment request;
        protocol::v12::WriteAssignment(metadata, contract.request.deadline, &request);

        task::v12::BoundTaskResponse response;
        channel->CallMethod(
            node::v12::NodeExecutionService::descriptor()->FindMethodByName("PublishTask"), &controller, &request,
            &response, nullptr
        );
        if (controller.Failed() || response.result_case() != task::v12::BoundTaskResponse::kRemainingTimeout) {
            return TaskReport{
                execution_contract::ExecutionFailure{
                    execution_contract::ExecutionCode::kTransportFailure,
                    {},
                    std::nullopt,
                    execution_contract::ExecutionFact::kMayContinue
                },
                "下游握手失败：" + controller.ErrorText()
            };
        }
        return contract;
    };
    TaskPublication publication(
        nodes, TaskPublicationOptions{{endpoint, nodeId}, TaskStreamOptions{callerFiles}, {}}, std::move(local)
    );
    publication.BindCoordinator(tasks);
    TaskControlRpc rpc(tasks, publication, controlId, 4 * payload::kChunkBytes);
    brpc::Server controlServer;
    ASSERT_TRUE(rpc.RegisterServices(controlServer));
    ASSERT_EQ(controlServer.Start("127.0.0.1:0", nullptr), 0);
    TaskInvocationClient controlProxy(
        "127.0.0.1:" + std::to_string(controlServer.listen_address().port), BindTaskControlRpc(), nodeId
    );
    PluginInvocationRpc parentRpc(
        nodeTasks, nodeId, 4 * payload::kChunkBytes, {},
        [&](TaskStreamChildRequest child) -> std::variant<TaskRelay::Dispatch, TaskReport> {
            if (!GetParam()) {
                return publication.PrepareChildStream(std::move(child));
            }
            TaskRelay::Dispatch dispatch;
            dispatch.contract = child;
            dispatch.callbacks.complete = [](TaskReport) {};
            dispatch.open = [&controlProxy, child](TaskRelay::Session& relay) {
                return controlProxy.OpenChildStream(child, relay);
            };
            return dispatch;
        }
    );
    brpc::Server parentServer;
    ASSERT_TRUE(parentRpc.RegisterServices(parentServer));
    ASSERT_EQ(parentServer.Start("127.0.0.1:0", nullptr), 0);
    TaskInvocationClient parentClient(
        "127.0.0.1:" + std::to_string(parentServer.listen_address().port), plugin::BindPluginTaskRpc(), pluginId
    );
    const std::string body(payload::kChunkBytes + 77, 'x');
    const TaskStreamChildRequest child{
        {GenerateUuidV4(), std::nullopt, 4 * payload::kChunkBytes, 0, deadline},
        {definition.contract.release.pluginId, "child"},
        {parent.assignment.binding.taskId, pluginId, nodeId},
        controlId
    };
    std::promise<TaskOutcome> completion;
    auto result = completion.get_future();
    std::promise<void> callbackRelease;
    auto released = callbackRelease.get_future().share();
    struct ReleaseOnExit
    {
        std::promise<void>& release;
        ~ReleaseOnExit()
        {
            try {
                release.set_value();
            } catch (const std::future_error& error) {
                if (error.code() != std::make_error_code(std::future_errc::promise_already_satisfied)) {
                    ADD_FAILURE() << "释放测试回调等待失败：" << error.what();
                }
            }
        }
    } releaseOnExit{callbackRelease};
    auto cancel = parentClient.InvokeTaskAsync(
        child, payload::Payload(body), callerStreams, {},
        [&completion, released](TaskOutcome outcome) {
            completion.set_value(std::move(outcome));
            released.wait();
        }
    );
    ASSERT_TRUE(cancel);
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    auto delivered = result.get();
    ASSERT_TRUE(delivered.IsSucceeded()) << delivered.message;
    EXPECT_EQ(parentClient.ActiveCalls(), 1U);
    EXPECT_FALSE(parentClient.WaitDrained(10ms));
    EXPECT_FALSE(callerStreams.WaitDrained(10ms));
    callbackRelease.set_value();
    auto& success = std::get<TaskSuccess>(delivered.value);
    EXPECT_FALSE(success.result.IsMemory());
    EXPECT_TRUE(worker.inputWasFile);
    EXPECT_EQ(worker.calls, 1);
    auto rejectedChild = child;
    rejectedChild.request.requestId = GenerateUuidV4();
    rejectedChild.caller.nodeInstanceId = GenerateUuidV4();
    std::promise<TaskOutcome> rejection;
    auto rejected = rejection.get_future();
    auto cancelRejected = parentClient.InvokeTaskAsync(
        rejectedChild, payload::Payload(body), callerStreams, {},
        [&rejection](TaskOutcome outcome) { rejection.set_value(std::move(outcome)); }
    );
    ASSERT_EQ(rejected.wait_for(3s), std::future_status::ready);
    const auto rejectedOutcome = rejected.get();
    EXPECT_EQ(rejectedOutcome.Code(), execution_contract::ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(rejectedOutcome.WasNotStarted());
    EXPECT_EQ(worker.calls, 1);
    callerStreams.Close();
    parentRpc.CloseStreams();
    rpc.CloseStreams();
    publication.Close();
    workerStreams.Close();
    EXPECT_TRUE(callerStreams.WaitDrained(2s));
    parentClient.Close();
    EXPECT_TRUE(parentClient.WaitDrained(2s));
    EXPECT_EQ(parentClient.ActiveCalls(), 0U);
    EXPECT_TRUE(parentRpc.WaitStreamsDrained(2s));
    EXPECT_TRUE(rpc.WaitStreamsDrained(2s));
    EXPECT_TRUE(publication.WaitDrainedUntil(std::chrono::steady_clock::now() + 2s));
    EXPECT_TRUE(workerStreams.WaitDrained(2s));
    EXPECT_TRUE(
        tasks.ReportExecutionState({childTaskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, nodeId)
    );
    parentDone(
        execution_contract::ExecutionOutcome::Failed(execution_contract::ExecutionCode::kCancelled, "结束测试父任务")
    );
    parentDone = {};
    EXPECT_TRUE(tasks.ReportExecutionState(
        {parent.assignment.binding.taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, nodeId
    ));
    tasks.FinishRoot(rootId);
    tasks.Close();
    EXPECT_TRUE(tasks.WaitDrained(2s));
    const TaskReport parentStopped{
        execution_contract::ExecutionFailure{
            execution_contract::ExecutionCode::kCancelled,
            {},
            std::nullopt,
            execution_contract::ExecutionFact::kUnspecified
        },
        "结束测试父任务"
    };
    parentTask->RecordDelivery(parentStopped);
    parentTask->Complete(parentStopped);
    EXPECT_TRUE(nodeTasks.ReportTaskResult(parent.assignment.binding.taskId, pluginId, parentStopped));
    EXPECT_TRUE(nodeTasks.ReportTaskResult(parent.assignment.binding.taskId, pluginId, parentStopped));
    EXPECT_TRUE(nodeTasks.ReportExecutionState(
        {parent.assignment.binding.taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, pluginId
    ));
    parentTask.reset();
    controlProxy.Close();
    EXPECT_TRUE(controlProxy.WaitDrained(2s));
    EXPECT_TRUE(nodeTasks.Stop());
    pluginService.Stop();
    parentServer.Stop(0);
    parentServer.Join();
    controlServer.Stop(0);
    controlServer.Join();
    workerServer.Stop(0);
    workerServer.Join();
    EXPECT_EQ(std::get<std::string>(std::move(success.result).TakeBytes(body.size())), body);
    nodes.Stop();
}
INSTANTIATE_TEST_SUITE_P(LocalAndRemoteControl, TaskDeliveryTest, ::testing::Bool());
}  // namespace
}  // namespace dcp

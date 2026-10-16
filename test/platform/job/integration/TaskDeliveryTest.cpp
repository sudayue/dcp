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
#include "job/TaskControlRpc.h"
#include "job/TaskCoordinator.h"
#include "node/NodeService.h"
#include "node/TaskControlRpcBinding.h"
#include "node_execution_v10.pb.h"
#include "plugins/framework/execution/PluginTaskRpcBinding.h"
#include "support/NativeTaskTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/PluginCapabilitiesTestSupport.h"
#include "support/RootCallTestSupport.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskInvocationClient.h"
#include "transport/TaskStream.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;

class ChildWorker final : public node::v10::NodeExecutionService
{
public:
    explicit ChildWorker(TaskStream& streams)
        : streams(streams)
    {
    }
    void PublishTask(
        google::protobuf::RpcController* raw, const task::v10::BoundTaskHeader* request,
        task::v10::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard completion(done);
        std::string error;
        const auto metadata = protocol::v10::ReadStreamAuthorization(*request, 4 * payload::kChunkBytes, error);
        if (!metadata) {
            raw->SetFailed(error);
            return;
        }
        TaskStreamContract contract;
        contract.request.requestId = metadata->requestId;
        contract.selection = metadata->selection;
        contract.inputEncoding = metadata->inputEncoding;
        contract.outputEncoding = metadata->inputEncoding;
        contract.pluginInstanceId = metadata->binding.pluginInstanceId;
        contract.request.inputSize = metadata->inputSize;
        contract.request.maxResultSize = metadata->maxResultSize;
        contract.request.deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(metadata->remainingTimeout);
        const execution_contract::ExecutionReceipt receipt{
            metadata->selection.release, metadata->selection.operation, metadata->binding.pluginInstanceId
        };
        TaskStreamExecutorCallbacks callbacks;
        callbacks.execute = [this, receipt](TaskRequest input, TaskDone done) {
            ++calls;
            inputWasFile = !input.input.IsMemory();
            done(TaskOutcome::Succeeded(input.inputEncoding, std::move(input.input), "子结果已回传", receipt));
        };
        auto session = streams.Accept(*static_cast<brpc::Controller*>(raw), std::move(contract), std::move(callbacks));

        if (session) {
            response->set_remaining_timeout(metadata->remainingTimeout);
        } else {
            response->mutable_error()->set_code(execution::v10::ExecutionError::UNAVAILABLE);
        }
    }
    TaskStream& streams;
    std::atomic<int> calls{0};
    std::atomic<bool> inputWasFile{false};
};

class TaskDeliveryTest : public ::testing::TestWithParam<bool>
{
};
TEST_P(TaskDeliveryTest, ParentNodeRelaysLargeChildResultToDirectCallerWithoutOwningPayload)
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
    const PluginDefinition definition{
        {"test.child", "1.0", std::string(64, 'a')},
        "子任务交付测试",
        {{"parent", schema, schema, PluginOperationKind::kWorkflow},
         {"child", schema, schema, PluginOperationKind::kCompute, PluginOperationVisibility::kInternal}},
        {}
    };
    NodeService nodes({});
    ASSERT_TRUE(nodes.Start());
    ASSERT_TRUE(nodes.RegisterNode(endpoint, nodeId, 64).accepted);
    ASSERT_TRUE(
        nodes
            .ApplyReleaseReport(
                {{endpoint, nodeId}, {{pluginId, endpoint, "测试实例", test::AdvertisePublication(definition)}}, 1}
            )
            .accepted
    );
    execution_contract::BoundExecution parent;
    execution_contract::ExecutionDone parentDone;
    TaskExecutionPort port;
    port = [&](NodeDispatchTarget, execution_contract::BoundExecution invocation, TaskTimePoint,
               TaskPayloadReceiverFactory, TaskDone done) {
        parent = std::move(invocation);
        parentDone = test::TaskResultAdapter(std::move(done));
    };
    TaskCoordinator tasks(controlId, nodes, std::move(port));
    execution_contract::ExecutionCall root;
    root.target = definition.release;
    root.request = {GenerateUuidV4(), "parent", schema, ""};
    const auto rootId = GenerateUuidV4();
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    ASSERT_FALSE(tasks.AdmitRoot(rootId, test::PrepareRootCall(nodes, root, deadline)));
    tasks.ExecuteRoot(rootId, std::move(root), deadline, {}, [](TaskOutcome) {});
    ASSERT_TRUE(parentDone);

    PluginDirectory pluginDirectory;
    PluginService pluginService({}, pluginDirectory);
    ASSERT_TRUE(pluginService.Start());
    ASSERT_TRUE(pluginDirectory
                    .RegisterPlugin(test::EnabledRegistration(PluginInstanceAdvertisement{
                        pluginId, endpoint, "父调用测试", {definition, test::EnabledCapabilities(definition)}
                    }))
                    .IsSuccess());
    NodeExecutionService nodeTasks({64}, pluginService);
    nodeTasks.ConfigureTasks(
        nodeId, [controlId] { return controlId; },
        [&tasks](execution_contract::ExecutionAuthorization& metadata) { return tasks.ConfirmTaskBinding(metadata); }
    );
    ASSERT_TRUE(nodeTasks.Start());
    const execution_contract::ExecutionAuthorization parentMetadata{
        dcp::PluginSelection{parent.target, parent.request.operation},
        parent.binding,
        parent.request.requestId,
        2000,
        4 * payload::kChunkBytes,
        0,
        nodeId,
        schema
    };
    auto preparedParent = nodeTasks.PrepareTask(parentMetadata, deadline);
    if (const auto* failure = std::get_if<TaskReport>(&preparedParent)) {
        ADD_FAILURE() << failure->message;
    }
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(preparedParent));
    auto parentTask = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(preparedParent));
    ASSERT_TRUE(nodeTasks.PublishTask(parentTask));
    auto offered = nodeTasks.FetchTask({endpoint, pluginId}, deadline);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
    ASSERT_TRUE(nodeTasks.ConnectTask(parent.binding.taskId, pluginId));
    auto parentAuthorization = parentMetadata;
    parentAuthorization.requesterInstanceId = pluginId;
    ASSERT_FALSE(nodeTasks.ClaimExecution(parentAuthorization));
    std::get<std::shared_ptr<NodeExecutionService::Task>>(offered).reset();

    std::string childTaskId;
    TaskControlRpc rpc(
        tasks, controlId, 4 * payload::kChunkBytes,
        [channel, &childTaskId](
            const NodeDispatchTarget& target, execution_contract::ExecutionAuthorization metadata,
            TaskStreamContract contract
        ) -> std::variant<TaskControlRpc::Dispatch, TaskReport> {
            childTaskId = metadata.binding.taskId;
            metadata.requesterInstanceId = metadata.binding.nodeInstanceId;
            TaskControlRpc::Dispatch dispatch;
            dispatch.contract = contract;
            dispatch.open = [channel, target, metadata,
                             contract](TaskRelay::Session& relay) -> std::variant<TaskStreamContract, TaskReport> {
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
                task::v10::BoundTaskHeader request;
                protocol::v10::WriteStreamAuthorization(metadata, target.nodeInstanceId, &request);

                task::v10::BoundTaskResponse response;
                channel->CallMethod(
                    node::v10::NodeExecutionService::descriptor()->FindMethodByName("PublishTask"), &controller,
                    &request, &response, nullptr
                );
                if (controller.Failed() || response.result_case() != task::v10::BoundTaskResponse::kRemainingTimeout) {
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
            return dispatch;
        }
    );
    brpc::Server controlServer;
    ASSERT_TRUE(rpc.RegisterServices(controlServer));
    ASSERT_EQ(controlServer.Start("127.0.0.1:0", nullptr), 0);
    TaskInvocationClient controlProxy(
        "127.0.0.1:" + std::to_string(controlServer.listen_address().port), BindTaskControlRpc(), nodeId
    );
    PluginInvocationRpc parentRpc(
        nodeTasks, nodeId, 4 * payload::kChunkBytes, {},
        [&](execution_contract::ChildCallMetadata metadata,
            TaskStreamChildRequest child) -> std::variant<TaskRelay::Dispatch, TaskReport> {
            if (!GetParam()) {
                return rpc.PrepareChildStream(std::move(metadata), std::move(child));
            }
            TaskRelay::Dispatch dispatch;
            dispatch.contract = child;
            dispatch.callbacks.complete = [](TaskReport) {};
            dispatch.open = [&controlProxy, metadata, child](TaskRelay::Session& relay) {
                return controlProxy.OpenChildStream(metadata, metadata.expectedControlInstanceId, relay, child);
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
    const execution_contract::ChildCallMetadata child{
        {{definition.release.pluginId, "child"}, GenerateUuidV4(), body.size(), 2000, 4 * payload::kChunkBytes, schema},
        parent.binding.taskId,
        nodeId,
        pluginId,
        pluginId,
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
        child, payload::Payload(body), deadline, callerStreams, {},
        [&completion, released](TaskOutcome outcome) {
            completion.set_value(std::move(outcome));
            released.wait();
        },
        nodeId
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
    rejectedChild.call.requestId = GenerateUuidV4();
    rejectedChild.expectedNodeInstanceId = GenerateUuidV4();
    std::promise<TaskOutcome> rejection;
    auto rejected = rejection.get_future();
    auto cancelRejected = parentClient.InvokeTaskAsync(
        rejectedChild, payload::Payload(body), deadline, callerStreams, {},
        [&rejection](TaskOutcome outcome) { rejection.set_value(std::move(outcome)); }, nodeId
    );
    ASSERT_EQ(rejected.wait_for(3s), std::future_status::ready);
    const auto rejectedOutcome = rejected.get();
    EXPECT_EQ(rejectedOutcome.Code(), execution_contract::ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(rejectedOutcome.WasNotStarted());
    EXPECT_EQ(worker.calls, 1);
    callerStreams.Close();
    parentRpc.CloseStreams();
    rpc.CloseStreams();
    workerStreams.Close();
    EXPECT_TRUE(callerStreams.WaitDrained(2s));
    parentClient.Close();
    EXPECT_TRUE(parentClient.WaitDrained(2s));
    EXPECT_EQ(parentClient.ActiveCalls(), 0U);
    EXPECT_TRUE(parentRpc.WaitStreamsDrained(2s));
    EXPECT_TRUE(rpc.WaitStreamsDrained(2s));
    EXPECT_TRUE(workerStreams.WaitDrained(2s));
    EXPECT_TRUE(tasks.ReportExecutionExited(childTaskId));
    parentDone(
        execution_contract::ExecutionOutcome::Failed(execution_contract::ExecutionCode::kCancelled, "结束测试父任务")
    );
    parentDone = {};
    EXPECT_TRUE(tasks.ReportExecutionExited(parent.binding.taskId));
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
    EXPECT_TRUE(nodeTasks.ReportTaskResult(parent.binding.taskId, pluginId, parentStopped));
    EXPECT_TRUE(nodeTasks.ReportTaskResult(parent.binding.taskId, pluginId, parentStopped));
    EXPECT_TRUE(nodeTasks.ReportExecutionState(
        {parent.binding.taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, pluginId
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

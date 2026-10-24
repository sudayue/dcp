#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "execution/NodeExecutionService.h"
#include "execution/PluginInvocationRpc.h"
#include "infra/identity/Uuid.h"
#include "node/NodeService.h"
#include "node_execution.pb.h"
#include "platform/task/TaskTypes.h"
#include "plugins/framework/delivery/PluginTaskRpcBinding.h"
#include "support/NativeTaskTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/PluginRegistrationTestSupport.h"
#include "support/ScopeExit.h"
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
constexpr std::size_t kParentResultLimitBytes = 64 * 1024;
using namespace std::chrono_literals;

class ChildWorker final : public dcp::node::NodeExecutionService
{
public:
    explicit ChildWorker(TaskStream& streams)
        : streams(streams)
    {
    }
    void PublishTask(
        google::protobuf::RpcController* raw, const dcp::task::TaskAssignment* request,
        dcp::task::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard completion(done);
        std::string error;
        const auto metadata = protocol::ReadAssignment(*request, error);
        if (!metadata) {
            raw->SetFailed(error);
            return;
        }
        if (++publications == 1) {
            assignment.set_value(metadata->binding.taskId);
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
            response->mutable_error()->set_code(dcp::execution::ExecutionError::UNAVAILABLE);
        }
    }
    EnabledOperation capability{
        {"child", PayloadEncoding::kProtobuf, PayloadEncoding::kProtobuf},
        4 * payload::kChunkBytes,
        2 * payload::kChunkBytes
    };
    TaskStream& streams;
    std::promise<std::string> assignment;
    std::atomic<int> publications{0};
    std::atomic<int> calls{0};
    std::atomic<bool> inputWasFile{false};
};

enum class SelectedResponseFault
{
    kWrongOperation,
    kZeroResultLimit,
    kZeroRemaining,
    kExtendedRemaining,
    kExpiredRemaining
};

/** @brief 保留接收端真实合同，只破坏线上握手响应，观察来源是否在正文之前拒绝。 */
class SelectedResponseWorker final : public dcp::workflow::WorkflowService
{
public:
    SelectedResponseWorker(TaskStream& streams, SelectedResponseFault fault)
        : m_streams(streams)
        , m_fault(fault)
    {
    }
    ~SelectedResponseWorker() override
    {
        m_streams.Close();
        test::RequireTestDrain(m_streams.WaitDrained(2s), "所选操作故障接收流");
    }
    void InvokeChildStream(
        google::protobuf::RpcController* raw, const dcp::workflow::ChildTaskHeader* request,
        dcp::workflow::ChildTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard completion(done);
        auto& controller = *static_cast<brpc::Controller*>(raw);
        std::string error;
        const auto bytes = TaskStream::ReadInputSize(controller, 1024, error);
        if (!bytes) {
            controller.SetFailed(error);
            return;
        }
        TaskStreamContract contract;
        contract.request = {
            request->request_id(), *bytes, 1024, 1024,
            std::chrono::steady_clock::now() + std::chrono::milliseconds(request->remaining_timeout())
        };
        contract.selection = {{request->plugin_id(), "1.0"}, request->operation()};
        contract.inputEncoding = PayloadEncoding::kProtobuf;
        contract.outputEncoding = PayloadEncoding::kProtobuf;
        contract.pluginInstanceId = m_instanceId;
        const execution_contract::ExecutionReceipt receipt{
            contract.selection.release, contract.selection.operation, m_instanceId
        };
        TaskStreamExecutorCallbacks callbacks;
        callbacks.execute = [this, receipt](TaskRequest input, TaskDone complete) {
            ++executions;
            complete(TaskOutcome::Succeeded(PayloadEncoding::kProtobuf, std::move(input.input), {}, receipt));
        };
        if (!m_streams.Accept(controller, contract, std::move(callbacks))) {
            controller.SetFailed("所选操作故障测试流接纳失败");
            return;
        }
        auto& selected = *response->mutable_selected();
        selected.mutable_target()->set_plugin_id(contract.selection.release.pluginId);
        selected.mutable_target()->set_exact_version(contract.selection.release.version);
        selected.mutable_target()->set_operation(contract.selection.operation);
        selected.set_input_encoding(dcp::execution::PROTOBUF);
        selected.set_output_encoding(dcp::execution::PROTOBUF);
        selected.set_plugin_instance_id(m_instanceId);
        selected.set_max_result_size(contract.request.maxResultSize);
        selected.set_remaining_timeout(request->remaining_timeout());
        switch (m_fault) {
            case SelectedResponseFault::kWrongOperation:
                selected.mutable_target()->set_operation("unrequested");
                break;
            case SelectedResponseFault::kZeroResultLimit:
                selected.set_max_result_size(0);
                break;
            case SelectedResponseFault::kZeroRemaining:
                selected.set_remaining_timeout(0);
                break;
            case SelectedResponseFault::kExtendedRemaining:
                selected.set_remaining_timeout(request->remaining_timeout() + 1);
                break;
            case SelectedResponseFault::kExpiredRemaining:
                // 返回的1毫秒窗口按调用发起时刻换算；至少20毫秒的本跳等待确保它已经过去。
                selected.set_remaining_timeout(1);
                std::this_thread::sleep_for(20ms);
                break;
        }
    }
    std::atomic<int> executions{0};

private:
    TaskStream& m_streams;
    const SelectedResponseFault m_fault;
    const std::string m_instanceId = GenerateUuidV4();
};

/** @brief 真实中转会话调用正式同步客户端；错误沿握手返回，不能启动正文。 */
class SelectedResponseProxy final : public dcp::workflow::WorkflowService
{
public:
    explicit SelectedResponseProxy(const std::string& downstream)
        : m_client(downstream, BindTaskControlRpc(), GenerateUuidV4())
    {
    }
    ~SelectedResponseProxy() override { test::RequireTestDrain(CloseAndDrain(), "所选操作故障中转"); }
    void InvokeChildStream(
        google::protobuf::RpcController* raw, const dcp::workflow::ChildTaskHeader* request,
        dcp::workflow::ChildTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard completion(done);
        auto& controller = *static_cast<brpc::Controller*>(raw);
        std::string error;
        auto child = protocol::ReadChildMetadata(*request, std::chrono::steady_clock::now(), error);
        const auto bytes = TaskStream::ReadInputSize(controller, 1024, error);
        if (!child || !bytes) {
            controller.SetFailed(error);
            return;
        }
        child->request.inputSize = *bytes;
        child->request.maxInputSize = 1024;
        TaskRelayCallbacks callbacks;
        callbacks.complete = [this](TaskReport) { ++notifications; };
        auto session = m_relay.AcceptChild(controller, *child, std::move(callbacks));
        if (!session) {
            controller.SetFailed("所选操作故障测试中转接纳失败");
            return;
        }
        auto opened = m_client.OpenChildStream(*child, *session);
        if (auto* failure = std::get_if<TaskReport>(&opened)) {
            session->RejectHandshake(*failure);
            protocol::WriteExecutionError(
                std::get<execution_contract::ExecutionFailure>(failure->value), failure->message,
                response->mutable_error()
            );
            return;
        }
        ++acceptedSelections;
        // 若线上非法响应被误接纳，测试同时观察这一事实；正常转发不掩盖客户端的错误返回。
        const auto& contract = std::get<TaskStreamContract>(opened);
        if (!session->BindHandshakeContract(contract) || !session->ConfirmHandshake()) {
            controller.SetFailed("所选操作故障测试中转合同提交失败");
            session->Cancel();
            return;
        }
        auto& selected = *response->mutable_selected();
        selected.mutable_target()->set_plugin_id(contract.selection.release.pluginId);
        selected.mutable_target()->set_exact_version(contract.selection.release.version);
        selected.mutable_target()->set_operation(contract.selection.operation);
        selected.set_input_encoding(protocol::WritePayloadEncoding(contract.inputEncoding));
        selected.set_output_encoding(protocol::WritePayloadEncoding(contract.outputEncoding));
        selected.set_plugin_instance_id(contract.pluginInstanceId);
        selected.set_max_result_size(contract.request.maxResultSize);
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   contract.request.deadline - std::chrono::steady_clock::now()
        )
                                   .count();
        selected.set_remaining_timeout(static_cast<std::uint64_t>(std::max<std::int64_t>(0, remaining)));
    }
    bool CloseAndDrain()
    {
        m_relay.Close();
        m_client.Close();
        const bool relayDrained = m_relay.WaitDrained(2s);
        const bool clientDrained = m_client.WaitDrained(2s);
        return relayDrained && clientDrained;
    }
    std::atomic<int> acceptedSelections{0};
    std::atomic<int> notifications{0};

private:
    TaskInvocationClient m_client;
    TaskRelay m_relay;
};

/** @brief 保证测试提前返回也先停止Server，再释放其借用的服务与流。 */
class WorkflowTestServer final
{
public:
    explicit WorkflowTestServer(dcp::workflow::WorkflowService& service)
    {
        if (m_server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
            m_server.Start("127.0.0.1:0", nullptr) != 0) {
            throw std::runtime_error("所选操作握手测试监听失败");
        }
    }
    ~WorkflowTestServer()
    {
        m_server.Stop(0);
        m_server.Join();
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }

private:
    brpc::Server m_server;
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
    // 每端普通正文预算为 1 MiB，另留关键传输额度，验证大正文确实经过文件接收与发送。
    auto makeStreamOptions = [](const auto& files) {
        TaskStreamOptions streamOptions{files};
        streamOptions.memoryBudget =
            std::make_shared<memory::MemoryBudget>(4 * payload::kChunkBytes, 3 * payload::kChunkBytes);
        return streamOptions;
    };
    TaskStream callerStreams(makeStreamOptions(callerFiles));
    TaskStream workerStreams(makeStreamOptions(workerFiles));
    ChildWorker worker(workerStreams);
    auto childAssignment = worker.assignment.get_future();
    brpc::Server workerServer;
    ASSERT_EQ(workerServer.AddService(&worker, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(workerServer.Start("127.0.0.1:0", nullptr), 0);
    auto channel = std::make_shared<brpc::Channel>();
    ASSERT_EQ(channel->Init(("127.0.0.1:" + std::to_string(workerServer.listen_address().port)).c_str(), nullptr), 0);

    const auto controlId = GenerateUuidV4();
    const auto nodeId = GenerateUuidV4();
    const auto pluginId = GenerateUuidV4();
    const auto endpoint = "127.0.0.1:" + std::to_string(workerServer.listen_address().port);
    constexpr auto schema = execution_contract::PayloadEncoding::kProtobuf;
    const auto definition = test::MakePublication(
        {"test.child", "1.0"}, "子任务交付测试", {{"parent", schema, schema}, {"child", schema, schema}}
    );
    NodeService nodes({});
    ASSERT_TRUE(nodes.Start());
    ASSERT_TRUE(nodes.RegisterNode(endpoint, nodeId, 64).accepted);
    auto advertised = test::AdvertisePublication(definition);
    advertised.enabledOperations.at(0).maxResultBytes = kParentResultLimitBytes;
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

    LocalTaskExecutionPorts local;
    local.execute = [](BoundExecution, TaskStream&, TaskPayloadReceiverFactory, TaskDone done) {
        done(TaskOutcome::Failed(execution_contract::ExecutionCode::kInternal, "测试不应重新派发父任务"));
    };
    local.cancel = [](const std::string&, execution_contract::ExecutionCode) { return false; };
    local.relay = [channel, &advertised](
                      execution_contract::ExecutionAssignment metadata, TaskRelay::Session& relay,
                      TaskStreamContract contract
                  ) -> std::variant<TaskStreamContract, TaskReport> {
        const auto* capability = advertised.FindOperation("child");
        if (!capability) {
            ADD_FAILURE() << "选中实例缺少冻结的 child 操作配置";
            return TaskReport::Failed(execution_contract::ExecutionCode::kInternal, "测试选择缺少实例配置");
        }
        EXPECT_EQ(capability->maxResultBytes, 2 * payload::kChunkBytes);
        EXPECT_EQ(contract.request.maxResultSize, capability->maxResultBytes);
        EXPECT_GT(contract.request.maxResultSize, kParentResultLimitBytes);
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
        dcp::task::TaskAssignment request;
        protocol::WriteAssignment(metadata, contract.request.deadline, &request);

        dcp::task::BoundTaskResponse response;
        channel->CallMethod(
            dcp::node::NodeExecutionService::descriptor()->FindMethodByName("PublishTask"), &controller, &request,
            &response, nullptr
        );
        if (controller.Failed() || response.result_case() != dcp::task::BoundTaskResponse::kRemainingTimeout) {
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
        nodes, TaskPublicationOptions{{endpoint, nodeId}, TaskStreamOptions{callerFiles}, {}},
        GetParam() ? LocalTaskExecutionPorts{} : std::move(local)
    );
    publication.BindCoordinator(tasks);
    TaskControlRpc rpc(tasks, publication, controlId, 4 * payload::kChunkBytes);
    brpc::Server controlServer;
    ASSERT_TRUE(rpc.RegisterServices(controlServer));
    ASSERT_EQ(controlServer.Start("127.0.0.1:0", nullptr), 0);
    TaskInvocationClient controlProxy(
        "127.0.0.1:" + std::to_string(controlServer.listen_address().port), BindTaskControlRpc(), nodeId
    );
    std::atomic<int> rejectedOpens{0};
    PluginInvocationRpc parentRpc(
        nodeTasks, nodeId, 4 * payload::kChunkBytes, {},
        [&](TaskStreamChildRequest child) -> std::variant<TaskRelay::Dispatch, TaskReport> {
            if (!GetParam()) {
                auto prepared = publication.PrepareChildStream(std::move(child));
                if (auto* dispatch = std::get_if<TaskRelay::Dispatch>(&prepared)) {
                    const auto initialContract = std::get<TaskStreamContract>(dispatch->contract);
                    dispatch->open = [open = std::move(dispatch->open), initialContract,
                                      &rejectedOpens](TaskRelay::Session& relay
                                     ) -> std::variant<TaskStreamContract, TaskReport> {
                        auto competing = std::async(std::launch::async, [&open, &relay] { return open(relay); });
                        auto opened = open(relay);
                        auto competed = competing.get();
                        EXPECT_NE(
                            std::holds_alternative<TaskStreamContract>(opened),
                            std::holds_alternative<TaskStreamContract>(competed)
                        );
                        for (const auto* candidate : {&opened, &competed}) {
                            if (const auto* failure = std::get_if<TaskReport>(candidate)) {
                                EXPECT_EQ(failure->Code(), execution_contract::ExecutionCode::kUnavailable);
                                EXPECT_TRUE(failure->WasNotStarted());
                                ++rejectedOpens;
                            } else {
                                EXPECT_EQ(std::get<TaskStreamContract>(*candidate), initialContract);
                            }
                        }
                        const auto repeated = open(relay);
                        const auto* rejected = std::get_if<TaskReport>(&repeated);
                        EXPECT_NE(rejected, nullptr);
                        if (rejected) {
                            EXPECT_EQ(rejected->Code(), execution_contract::ExecutionCode::kUnavailable);
                            EXPECT_TRUE(rejected->WasNotStarted());
                            ++rejectedOpens;
                        }
                        return std::holds_alternative<TaskStreamContract>(opened) ? std::move(opened)
                                                                                  : std::move(competed);
                    };
                }
                return prepared;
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
    EXPECT_EQ(worker.publications.load(), 1);
    EXPECT_EQ(rejectedOpens.load(), GetParam() ? 0 : 2);
    const auto childTaskId = childAssignment.get();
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
TEST_P(TaskDeliveryTest, BothSelectedOperationConsumersRejectInvalidWireContractsBeforeInput)
{
    using execution_contract::ExecutionCode;
    for (const auto fault :
         {SelectedResponseFault::kWrongOperation, SelectedResponseFault::kZeroResultLimit,
          SelectedResponseFault::kZeroRemaining, SelectedResponseFault::kExtendedRemaining,
          SelectedResponseFault::kExpiredRemaining}) {
        SCOPED_TRACE(static_cast<int>(fault));
        const auto directory = std::filesystem::temp_directory_path() / ("dcp-selected-response-" + GenerateUuidV4());
        struct Cleanup
        {
            std::filesystem::path directory;
            ~Cleanup() { std::filesystem::remove_all(directory); }
        } cleanup{directory};
        storage::FileStoreOptions options;
        options.directory = directory / "source";
        options.minFreeSize = 0;
        auto sourceFiles = std::make_shared<storage::FileStore>(options);
        options.directory = directory / "worker";
        auto workerFiles = std::make_shared<storage::FileStore>(options);
        TaskStream sources({sourceFiles});
        TaskStream workers({workerFiles});
        SelectedResponseWorker worker(workers, fault);
        WorkflowTestServer downstream(worker);
        SelectedResponseProxy proxy(downstream.Endpoint());
        WorkflowTestServer intermediate(proxy);
        TaskInvocationClient client(
            GetParam() ? intermediate.Endpoint() : downstream.Endpoint(), plugin::BindPluginTaskRpc(), GenerateUuidV4()
        );
        TaskStreamChildRequest child{
            {GenerateUuidV4(), std::nullopt, 1024, 0, std::chrono::steady_clock::now() + 2s},
            {"test.child", "child"},
            {GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4()},
            GenerateUuidV4()
        };
        auto completion = std::make_shared<std::promise<TaskOutcome>>();
        auto result = completion->get_future();
        auto notifications = std::make_shared<std::atomic<int>>(0);
        auto cancellation = client.InvokeTaskAsync(
            std::move(child), payload::Payload("input"), sources, {},
            [completion, notifications](TaskOutcome outcome) {
                if (++*notifications == 1) {
                    completion->set_value(std::move(outcome));
                }
            }
        );
        ASSERT_TRUE(cancellation);
        ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
        const auto outcome = result.get();
        EXPECT_EQ(
            outcome.Code(), fault == SelectedResponseFault::kExpiredRemaining ? ExecutionCode::kTimeout
                                                                              : ExecutionCode::kTransportFailure
        ) << outcome.message;
        EXPECT_TRUE(outcome.ExecutionMayContinue());
        EXPECT_EQ(worker.executions.load(), 0);
        sources.Close();
        workers.Close();
        client.Close();
        EXPECT_TRUE(sources.WaitDrained(2s));
        EXPECT_TRUE(workers.WaitDrained(2s));
        EXPECT_TRUE(client.WaitDrained(2s));
        EXPECT_TRUE(proxy.CloseAndDrain());
        EXPECT_EQ(client.ActiveCalls(), 0U);
        EXPECT_EQ(sources.Snapshot().sessions, 0U);
        EXPECT_EQ(workers.Snapshot().sessions, 0U);
        EXPECT_EQ(worker.executions.load(), 0);
        EXPECT_EQ(notifications->load(), 1);
        EXPECT_EQ(proxy.acceptedSelections.load(), 0);
        EXPECT_EQ(proxy.notifications.load(), GetParam() ? 1 : 0);
    }
}

INSTANTIATE_TEST_SUITE_P(LocalAndRemoteControl, TaskDeliveryTest, ::testing::Bool());
}  // namespace
}  // namespace dcp

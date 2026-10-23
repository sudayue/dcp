#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <brpc/controller.h>
#include <gtest/gtest.h>

#include "dcp/ProtocolNamespaces.h"
#include "infra/identity/Uuid.h"
#include "node/NodeService.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/ScopeExit.h"
#include "task/TaskControlRpc.h"
#include "task/TaskCoordinator.h"
#include "task/TaskPublication.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
namespace {
constexpr std::size_t kTestInputLimitBytes = 64 * 1024;
constexpr std::size_t kTestRootResultLimitBytes = 64 * 1024;
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;

struct Completion final : google::protobuf::Closure
{
    int calls = 0;
    void Run() override { ++calls; }
};

class TaskControlRpcTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-task-control-rpc-" + GenerateUuidV4());
        m_nodes = std::make_unique<NodeService>();
        ASSERT_TRUE(m_nodes->Start());
        const std::string endpoint = "127.0.0.1:9921";
        ASSERT_TRUE(m_nodes->RegisterNode(endpoint, m_nodeId, 8).accepted);
        constexpr auto kEncoding = execution_contract::PayloadEncoding::kJson;
        const auto publication = test::AdvertisePublication(
            test::MakePublication({"test.task-rpc", "1.0.0"}, "任务确认测试", {{"run", kEncoding, kEncoding}})
        );
        ASSERT_TRUE(m_nodes
                        ->ApplyReleaseReport(
                            {{endpoint, m_nodeId}, {{m_pluginId, "127.0.0.1:9922", "任务确认实例", publication}}, 1}
                        )
                        .accepted);
        m_tasks = std::make_unique<TaskCoordinator>(
            m_controlId, *m_nodes,
            [this](NodeDispatchTarget, BoundExecution execution, TaskPayloadReceiverFactory, TaskDone done) {
                m_assignment = std::move(execution.assignment);
                m_done = std::move(done);
            }
        );
        storage::FileStoreOptions files;
        files.directory = m_directory;
        files.minFreeSize = 0;
        m_publication = std::make_unique<TaskPublication>(
            *m_nodes, TaskPublicationOptions{{endpoint, m_nodeId}, {std::make_shared<storage::FileStore>(files)}, {}}
        );
        m_publication->BindCoordinator(*m_tasks);
        m_rpc = std::make_unique<TaskControlRpc>(*m_tasks, *m_publication, m_controlId, kTestInputLimitBytes);

        RootTaskAdmission root;
        root.requestId = GenerateUuidV4();
        root.selected.selection = {publication.contract.release, "run"};
        root.selected.releases = m_nodes->FreezeReleases();
        root.selected.maxResultSize = kTestRootResultLimitBytes;
        const auto admission = m_nodes->CheckAdmission(root.selected.selection, 0);
        ASSERT_TRUE(std::holds_alternative<PluginOperation>(admission));
        root.selected.operation = std::get<PluginOperation>(admission);
        root.deadline = std::chrono::steady_clock::now() + 30s;
        ASSERT_FALSE(m_tasks->AdmitRoot(m_rootId, root));
        payload::Payload input;
        ASSERT_TRUE(m_tasks->TryExecuteRoot(m_rootId, input, {{}, [](TaskOutcome) {}, {}}));
        ASSERT_TRUE(m_done);
    }
    void TearDown() override
    {
        if (m_rpc) {
            m_rpc->CloseStreams();
            test::RequireTestDrain(m_rpc->WaitStreamsDrained(1s), "任务确认 RPC");
        }
        m_rpc.reset();
        if (m_publication) {
            m_publication->Close();
            test::RequireTestDrain(m_publication->WaitDrainedUntil(std::chrono::steady_clock::now()), "任务发布");
        }
        m_publication.reset();
        if (m_tasks) {
            m_tasks->Close();
            if (m_done) {
                auto done = std::move(m_done);
                done(TaskOutcome::Failed(
                    ExecutionCode::kCancelled, "测试派发端口未执行算法", execution_contract::ExecutionFact::kNotStarted
                ));
            }
            m_tasks->FinishRoot(m_rootId);
            test::RequireTestDrain(m_tasks->WaitDrained(0ms), "任务确认协调器");
        }
        m_tasks.reset();
        if (m_nodes) {
            m_nodes->Stop();
        }
        m_nodes.reset();
        std::filesystem::remove_all(m_directory);
    }
    rpc::task::TaskAssignment Request(std::chrono::milliseconds timeout = 60s) const
    {
        rpc::task::TaskAssignment request;
        protocol::WriteAssignment(m_assignment, std::chrono::steady_clock::now() + timeout, &request);
        return request;
    }

    std::string m_controlId = GenerateUuidV4();
    std::string m_nodeId = GenerateUuidV4();
    std::string m_pluginId = GenerateUuidV4();
    std::string m_rootId = GenerateUuidV4();
    std::filesystem::path m_directory;
    std::unique_ptr<NodeService> m_nodes;
    std::unique_ptr<TaskCoordinator> m_tasks;
    std::unique_ptr<TaskPublication> m_publication;
    std::unique_ptr<TaskControlRpc> m_rpc;
    execution_contract::ExecutionAssignment m_assignment;
    TaskDone m_done;
};

TEST_F(TaskControlRpcTest, InvalidControlIdentityRejectsConstruction)
{
    EXPECT_THROW((TaskControlRpc{*m_tasks, *m_publication, "invalid", kTestInputLimitBytes}), std::invalid_argument);
}

TEST_F(TaskControlRpcTest, BindingConfirmationHonorsFrozenTaskAndEarlierDeadline)
{
    for (const auto timeout : {60s, 2s}) {
        const auto request = Request(timeout);
        const auto original = request.SerializeAsString();
        rpc::task::BoundTaskResponse response;
        response.mutable_error()->set_message("原响应必须清除");
        brpc::Controller controller;
        Completion completion;
        m_rpc->ConfirmTaskBinding(&controller, &request, &response, &completion);
        EXPECT_TRUE(response.has_remaining_timeout());
        EXPECT_GT(response.remaining_timeout(), 0U);
        const auto limit = timeout == 60s ? 30000U : 2000U;
        EXPECT_LE(response.remaining_timeout(), limit);
        EXPECT_EQ(request.SerializeAsString(), original);
        EXPECT_EQ(completion.calls, 1);
        EXPECT_FALSE(controller.Failed());
    }
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 1U);
}

TEST_F(TaskControlRpcTest, MalformedAssignmentAndWrongControlCannotConfirmBinding)
{
    struct InvalidAssignment
    {
        std::function<void(rpc::task::TaskAssignment&)> change;
        rpc::execution::ExecutionError::Code code;
    };
    const std::vector<InvalidAssignment> cases{
        {[](auto& request) { request.mutable_binding()->clear_task_id(); },
         rpc::execution::ExecutionError::INVALID_ARGUMENT},
        {[](auto& request) { request.mutable_binding()->set_root_task_id("invalid"); },
         rpc::execution::ExecutionError::INVALID_ARGUMENT},
        {[](auto& request) { request.clear_request_id(); }, rpc::execution::ExecutionError::INVALID_ARGUMENT},
        {[](auto& request) { request.set_remaining_timeout(0); }, rpc::execution::ExecutionError::INVALID_ARGUMENT},
        {[](auto& request) { request.mutable_binding()->set_control_instance_id(GenerateUuidV4()); },
         rpc::execution::ExecutionError::INSTANCE_MISMATCH},
    };
    for (const auto& invalid : cases) {
        auto request = Request();
        invalid.change(request);
        rpc::task::BoundTaskResponse response;
        response.set_remaining_timeout(1000);
        brpc::Controller controller;
        Completion completion;
        m_rpc->ConfirmTaskBinding(&controller, &request, &response, &completion);
        ASSERT_TRUE(response.has_error());
        EXPECT_EQ(response.error().code(), invalid.code);
        EXPECT_EQ(response.remaining_timeout(), 0U);
        EXPECT_EQ(completion.calls, 1);
        EXPECT_FALSE(controller.Failed());
    }
    rpc::task::BoundTaskResponse response;
    Completion completion;
    m_rpc->ConfirmTaskBinding(nullptr, nullptr, &response, &completion);
    EXPECT_TRUE(response.has_error());
    EXPECT_EQ(response.error().code(), rpc::execution::ExecutionError::INVALID_ARGUMENT);
    EXPECT_EQ(completion.calls, 1);
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 1U);
}

TEST_F(TaskControlRpcTest, BindingFailurePreservesActualCoordinatorReason)
{
    auto request = Request();
    request.mutable_binding()->set_plugin_instance_id(GenerateUuidV4());
    rpc::task::BoundTaskResponse response;
    Completion completion;
    m_rpc->ConfirmTaskBinding(nullptr, &request, &response, &completion);
    ASSERT_TRUE(response.has_error());
    EXPECT_EQ(response.error().code(), rpc::execution::ExecutionError::INSTANCE_MISMATCH);
    EXPECT_EQ(response.error().message(), "执行关联或节点代次与控制绑定不符");
    EXPECT_EQ(response.remaining_timeout(), 0U);
    EXPECT_EQ(completion.calls, 1);
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 1U);
}

TEST_F(TaskControlRpcTest, ClosedCoordinatorCannotAuthorizeAnExistingBinding)
{
    m_tasks->Close();
    const auto request = Request();
    rpc::task::BoundTaskResponse response;
    Completion completion;
    m_rpc->ConfirmTaskBinding(nullptr, &request, &response, &completion);
    ASSERT_TRUE(response.has_error());
    EXPECT_EQ(response.error().code(), rpc::execution::ExecutionError::INVALID_ARGUMENT);
    EXPECT_EQ(response.error().message(), "执行 taskId 未由当前控制任务树绑定");
    EXPECT_EQ(completion.calls, 1);
}
}  // namespace
}  // namespace dcp

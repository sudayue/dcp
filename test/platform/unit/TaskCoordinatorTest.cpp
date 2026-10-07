#include <chrono>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <unistd.h>

#include "Identity/Uuid.h"
#include "runtime/node/WorkerService.h"
#include "runtime/task/TaskCoordinator.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using execution_contract::ChildOutcome;
using execution_contract::ExecutionInvocation;
using execution_contract::ExecutionOutcome;

class TaskCoordinatorTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-task-coordinator-" + GenerateUuidV4());
        m_projection = std::make_unique<RuntimeDb>(RuntimeDbOptions{m_directory / "projection.db", "platform"});
        ASSERT_EQ(m_projection->Initialize(getpid()), RuntimeDbInitResult::kReady);
        m_nodes = std::make_unique<WorkerService>(WorkerServiceOptions{}, *m_projection);
        ASSERT_TRUE(m_nodes->Start());
        m_descriptor.pluginId = "test.task";
        m_descriptor.displayName = "任务授权测试";
        m_descriptor.version = "1.0.0";
        m_descriptor.packageDigest.assign(64, 'a');
        const PayloadSchema schema{"test.payload", 1, execution_contract::PayloadEncoding::kJson};
        m_descriptor.operations = {
            {"workflow", schema, schema, PluginOperationKind::kWorkflow},
            {"compute", schema, schema, PluginOperationKind::kCompute, PluginOperationVisibility::kInternal}
        };
        ASSERT_TRUE(m_nodes->RegisterWorker(m_endpoint, m_nodeId, 64).accepted);
        ASSERT_TRUE(m_nodes
                        ->ApplyReleaseReport(
                            {{m_endpoint, m_nodeId},
                             {{m_pluginId, "127.0.0.1:9501", "任务测试", MakePluginAdvertisement(m_descriptor)}},
                             1}
                        )
                        .accepted);
        JobExecutionPort port;
        port.execute = [this](
                           WorkerDispatchTarget, ExecutionInvocation invocation, JobTimePoint deadline,
                           execution_contract::ExecutionDone done
                       ) { m_issued.push_back({std::move(invocation), deadline, std::move(done)}); };
        m_tasks = std::make_unique<TaskCoordinator>(GenerateUuidV4(), *m_nodes, std::move(port));
    }
    void TearDown() override
    {
        m_tasks->Close();
        for (auto& issued : m_issued) {
            if (issued.done) {
                auto done = std::move(issued.done);
                done(ExecutionOutcome::Failed(execution_contract::ExecutionCode::kUnavailable, "关闭测试任务"));
            }
        }
        m_issued.clear();
        m_tasks.reset();
        m_nodes->Stop();
        m_nodes.reset();
        m_projection.reset();
        std::filesystem::remove_all(m_directory);
    }
    ExecutionInvocation Invocation(const std::string& operation)
    {
        ExecutionInvocation value;
        value.target = {m_descriptor.pluginId, m_descriptor.version, m_descriptor.packageDigest};
        value.request.requestId = GenerateUuidV4();
        value.request.operation = operation;
        value.request.input = {"test.payload", 1, execution_contract::PayloadEncoding::kJson, {}};
        return value;
    }
    void StartRoot()
    {
        auto invocation = Invocation("workflow");
        const auto deadline = JobTimePoint::clock::now() + 120s;
        ASSERT_FALSE(m_tasks->AdmitRoot(GenerateUuidV4(), invocation, deadline));
        m_tasks->ExecuteRoot(
            {m_endpoint, m_nodeId, m_descriptor, m_pluginId, "127.0.0.1:9501"}, std::move(invocation), deadline,
            [](ExecutionOutcome) {}
        );
        ASSERT_EQ(m_issued.size(), 1U);
    }
    struct Issued
    {
        ExecutionInvocation invocation;
        JobTimePoint deadline;
        execution_contract::ExecutionDone done;
    };
    std::string m_endpoint = "127.0.0.1:9500";
    std::string m_nodeId = GenerateUuidV4();
    std::string m_pluginId = GenerateUuidV4();
    PluginDescriptor m_descriptor;
    std::filesystem::path m_directory;
    std::unique_ptr<RuntimeDb> m_projection;
    std::unique_ptr<WorkerService> m_nodes;
    std::unique_ptr<TaskCoordinator> m_tasks;
    std::vector<Issued> m_issued;
};

TEST_F(TaskCoordinatorTest, RejectionCallbackThrowingIsStillDeliveredOnce)
{
    int calls = 0;
    EXPECT_NO_THROW(m_tasks->ExecuteRoot(
        {}, Invocation("workflow"), JobTimePoint::clock::now() + 1s,
        [&calls](ExecutionOutcome) {
            ++calls;
            throw std::runtime_error("回调异常");
        }
    ));
    EXPECT_EQ(calls, 1);
}

TEST_F(TaskCoordinatorTest, ChildCannotExtendShorterParentDeadline)
{
    StartRoot();
    auto parent = Invocation("workflow");
    parent.remainingTimeoutMs = 1000;
    parent.callerScope = m_issued[0].invocation.request.scope;
    const auto parentDeadline = JobTimePoint::clock::now() + 1s;
    m_tasks->InvokeChild(std::move(parent), parentDeadline, [](ChildOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    auto child = Invocation("compute");
    child.remainingTimeoutMs = 120000;
    child.callerScope = m_issued[1].invocation.request.scope;
    m_tasks->InvokeChild(std::move(child), JobTimePoint::clock::now() + 120s, [](ChildOutcome) {});
    ASSERT_EQ(m_issued.size(), 3U);
    EXPECT_LE(m_issued[2].deadline, parentDeadline);
    auto metadata = m_issued[2].invocation;
    metadata.remainingTimeoutMs = 120000;
    EXPECT_FALSE(m_tasks->AuthorizeExecution(metadata, 0));
    EXPECT_LE(metadata.remainingTimeoutMs, 1000U);
}
TEST_F(TaskCoordinatorTest, ExpiredShortParentCannotCreateMoreChildren)
{
    StartRoot();
    auto parent = Invocation("workflow");
    parent.callerScope = m_issued[0].invocation.request.scope;
    m_tasks->InvokeChild(std::move(parent), JobTimePoint::clock::now() + 20ms, [](ChildOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    std::this_thread::sleep_for(30ms);
    auto child = Invocation("compute");
    child.callerScope = m_issued[1].invocation.request.scope;
    std::optional<ChildOutcome> rejected;
    m_tasks->InvokeChild(std::move(child), JobTimePoint::clock::now() + 120s, [&rejected](ChildOutcome result) {
        rejected = std::move(result);
    });
    ASSERT_TRUE(rejected);
    EXPECT_EQ(rejected->outcome.Code(), execution_contract::ExecutionCode::kTimeout);
    EXPECT_EQ(m_issued.size(), 2U);
}

}  // namespace
}  // namespace dcp

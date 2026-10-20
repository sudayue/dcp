#include <chrono>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "node/NodeService.h"
#include "task/TaskCoordinator.h"
#include "task/TaskPublication.h"

namespace dcp {
namespace {
class TaskPublicationTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-task-publication-" + GenerateUuidV4());
        storage::FileStoreOptions files;
        files.directory = m_directory;
        files.minFreeSize = 0;
        m_files = std::make_shared<storage::FileStore>(files);
    }
    void TearDown() override
    {
        m_files.reset();
        std::filesystem::remove_all(m_directory);
    }
    TaskPublicationOptions Options() const { return {{"127.0.0.1:9921", m_nodeId}, TaskStreamOptions{m_files}, {}}; }
    LocalTaskExecutionPorts LocalPorts() const
    {
        LocalTaskExecutionPorts local;
        local.execute = [](BoundExecution, TaskStream&, TaskPayloadReceiverFactory, TaskDone done) {
            done(TaskOutcome::Failed(execution_contract::ExecutionCode::kCancelled, "测试本机执行同步返回"));
        };
        local.relay = [](execution_contract::ExecutionAssignment, TaskRelay::Session&, TaskStreamContract contract
                      ) -> std::variant<TaskStreamContract, TaskReport> { return contract; };
        local.cancel = [](const std::string&, execution_contract::ExecutionCode) { return true; };
        return local;
    }
    NodeService m_nodes{NodeServiceOptions{}};
    std::filesystem::path m_directory;
    std::shared_ptr<storage::FileStore> m_files;
    std::string m_nodeId = GenerateUuidV4();
};

TEST_F(TaskPublicationTest, ChildPreparationRequiresOneExplicitCoordinatorBinding)
{
    TaskPublication publication(m_nodes, Options());
    EXPECT_THROW(publication.PrepareChildStream({}), std::logic_error);
    TaskCoordinator tasks(
        GenerateUuidV4(), m_nodes, [](NodeDispatchTarget, BoundExecution, TaskPayloadReceiverFactory, TaskDone) {}
    );
    publication.BindCoordinator(tasks);
    EXPECT_THROW(publication.BindCoordinator(tasks), std::logic_error);
    const auto rejected = publication.PrepareChildStream({});
    EXPECT_TRUE(std::holds_alternative<TaskReport>(rejected));
}

TEST_F(TaskPublicationTest, RejectsPartialLocalPortsBeforePublishing)
{
    auto partial = LocalPorts();
    partial.relay = {};
    EXPECT_THROW((TaskPublication{m_nodes, Options(), std::move(partial)}), std::invalid_argument);
}

TEST_F(TaskPublicationTest, ExactLocalDeliveryKeepsSynchronousCompletionAndCountsOneDispatch)
{
    TaskPublication publication(m_nodes, Options(), LocalPorts());
    NodeDispatchTarget target;
    target.endpoint = "127.0.0.1:9921";
    target.nodeInstanceId = m_nodeId;
    std::size_t completions = 0;
    publication.Execute(target, {}, {}, [&](TaskOutcome outcome) {
        ++completions;
        EXPECT_EQ(outcome.Code(), execution_contract::ExecutionCode::kCancelled);
    });
    EXPECT_EQ(completions, 1U);
    EXPECT_EQ(publication.LocalDispatchCount(), 1U);
    publication.Close();
    EXPECT_TRUE(publication.WaitDrainedUntil(std::chrono::steady_clock::now()));
}

TEST_F(TaskPublicationTest, CancellationExceptionIsAnUnknownExitAndDoesNotEscape)
{
    auto local = LocalPorts();
    local.cancel = [](const std::string&, execution_contract::ExecutionCode) -> bool {
        throw std::runtime_error("测试本机取消端口异常");
    };
    TaskPublication publication(m_nodes, Options(), std::move(local));
    NodeDispatchTarget target;
    target.endpoint = "127.0.0.1:9921";
    target.nodeInstanceId = m_nodeId;
    EXPECT_FALSE(publication.Cancel(target, GenerateUuidV4(), execution_contract::ExecutionCode::kCancelled));
    EXPECT_EQ(publication.LocalDispatchCount(), 0U);
}
}  // namespace
}  // namespace dcp

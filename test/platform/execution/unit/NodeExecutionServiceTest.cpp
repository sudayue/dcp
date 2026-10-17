/**
 * @file NodeExecutionServiceTest.cpp
 * @brief Worker 同步计算与容量门禁测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "execution/ExecutionControlClient.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginDirectory.h"
#include "execution/PluginService.h"
#include "infra/identity/Uuid.h"
#include "support/AsyncExecution.h"
#include "support/ExecutionFixture.h"
#include "support/ExecutionResultTestSupport.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/PluginCapabilitiesTestSupport.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
using dcp::execution_contract::ExecutionCode;
using dcp::execution_contract::ExecutionSuccess;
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

node_execution::TimePoint Deadline()
{
    return node_execution::TimePoint::clock::now() + std::chrono::seconds(2);
}
std::size_t ActiveInvocations(PluginDirectory& directory, const std::string& instanceId)
{
    const auto instance = directory.Find(instanceId);
    if (!instance) {
        ADD_FAILURE() << "未找到测试实例：" << instanceId;
        return 0;
    }
    return instance->activeInvocations;
}

class TaskServiceLifecycleTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        PluginInstanceAdvertisement registration;
        registration.instanceId = test::kTestInstanceId;
        registration.instanceName = "生命周期测试";
        registration.rpcEndpoint = "127.0.0.1:9201";
        registration.advertisement.definition = test::TestDescriptor();
        ASSERT_TRUE(m_directory.RegisterPlugin(test::EnabledRegistration(registration)).IsSuccess());
        m_taskId = GenerateUuidV4();
        m_nodeId = GenerateUuidV4();
        m_controlId = GenerateUuidV4();
        m_tasks.ConfigureTasks(
            m_nodeId, [this] { return m_controlId; },
            [](const auto&, auto&) -> std::optional<execution_contract::ExecutionOutcome> { return std::nullopt; }
        );
        m_tasks.ConfigureLifecycle(
            [this](const auto&, const auto&) -> std::optional<execution_contract::ExecutionState> {
                const auto attempt = ++m_queryAttempts;
                if (m_throwQuery) {
                    if (attempt == 1) {
                        throw std::runtime_error("查询标准异常");
                    }
                    if (attempt == 2) {
                        throw 1;
                    }
                }
                if (m_queryDrained) {
                    return State(execution_contract::ExecutionPhase::kDrained);
                }
                return std::nullopt;
            },
            [this](const auto&, const auto&, auto) {
                const auto attempt = ++m_cancelAttempts;
                if (m_throwCancel) {
                    if (attempt == 1) {
                        throw std::runtime_error("取消标准异常");
                    }
                    if (attempt == 2) {
                        throw 2;
                    }
                }
                return true;
            },
            [this](const auto&, const std::string&) {
                const auto attempt = ++m_reportAttempts;
                if (m_throwReport) {
                    if (attempt == 1) {
                        throw std::runtime_error("报告标准异常");
                    }
                    if (attempt == 2) {
                        throw 3;
                    }
                }
                return m_acknowledged.load();
            }
        );
    }

    void TearDown() override
    {
        m_acknowledged = true;
        m_queryDrained = true;
        ConfirmResult();
        m_tail = {};
        m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained));
        EXPECT_TRUE(m_tasks.Stop());
    }

    void Launch()
    {
        ASSERT_TRUE(m_tasks.Start());
        auto invocation = test::TestInvocation("");
        invocation.assignment.binding.taskId = m_taskId;
        invocation.assignment.binding.rootTaskId = m_taskId;
        invocation.assignment.binding.pluginInstanceId = test::kTestInstanceId;
        invocation.assignment.binding.nodeInstanceId = m_nodeId;
        invocation.assignment.binding.controlInstanceId = m_controlId;
        invocation.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(10000);
        m_authorization = test::Assignment(invocation);
        auto prepared =
            m_tasks.PrepareTask(m_authorization, node_execution::TimePoint::clock::now() + std::chrono::seconds(10));
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(prepared));
        auto task = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(prepared));
        ASSERT_TRUE(m_tasks.PublishTask(task));
        auto fetched = m_tasks.FetchTask({task->Target().rpcEndpoint, task->Target().instanceId}, Deadline());
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(fetched));
        ASSERT_TRUE(m_tasks.ConnectTask(m_taskId, test::kTestInstanceId));

        ASSERT_FALSE(Claim(m_tasks, m_authorization));
        task->RecordDelivery(
            {TaskDelivered{
                 PayloadEncoding::kProtobuf,
                 0,
                 {m_authorization.selection.release, m_authorization.selection.operation, test::kTestInstanceId}
             },
             "已完整交付"}
        );
        m_tail = [task = std::move(task)] {};
        ASSERT_TRUE(m_tail);
    }

    execution_contract::ExecutionState State(execution_contract::ExecutionPhase phase) const
    {
        return {m_taskId, phase, execution_contract::ExecutionCode::kSucceeded, {}, {}};
    }

    void ConfirmResult()
    {
        const TaskReport result{
            TaskDelivered{
                PayloadEncoding::kProtobuf,
                0,
                {m_authorization.selection.release, m_authorization.selection.operation, test::kTestInstanceId}
            },
            "已完整交付"
        };
        m_tasks.ReportTaskResult(m_taskId, test::kTestInstanceId, result);
    }

    template <typename TPredicate>
    bool WaitFor(TPredicate predicate)
    {
        const auto deadline = node_execution::TimePoint::clock::now() + std::chrono::seconds(2);
        while (!predicate() && node_execution::TimePoint::clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return predicate();
    }

    std::string m_taskId;
    std::string m_nodeId;
    std::string m_controlId;
    execution_contract::ExecutionAssignment m_authorization;
    std::function<void()> m_tail;
    std::atomic<int> m_queryAttempts{0};
    std::atomic<int> m_cancelAttempts{0};
    std::atomic<int> m_reportAttempts{0};
    std::atomic<bool> m_queryDrained{false};
    std::atomic<bool> m_acknowledged{false};
    bool m_throwQuery = false;
    bool m_throwCancel = false;
    bool m_throwReport = false;
    PluginDirectory m_directory;
    PluginService m_plugins{{}, m_directory};
    NodeExecutionService m_tasks{{4, 1, 16, std::chrono::milliseconds(30)}, m_plugins};
};

TEST_F(TaskServiceLifecycleTest, QueriedExitRetainsReceiptUntilDelayedPluginReport)
{
    Launch();
    EXPECT_TRUE(Claim(m_tasks, m_authorization));
    m_acknowledged = true;
    m_tail = {};
    m_queryDrained = true;
    ASSERT_TRUE(WaitFor([this] { return ActiveInvocations(m_directory, test::kTestInstanceId) == 0; }));
    EXPECT_FALSE(m_tasks.Stop());
    EXPECT_TRUE(m_tasks.QueryExecutionState(m_taskId));
    EXPECT_FALSE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), GenerateUuidV4()));
    // 上游已接管后可拒绝重复报告，不能丢掉插件尚未取得的确认。
    m_acknowledged = false;
    ConfirmResult();
    EXPECT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), test::kTestInstanceId)
    );
    EXPECT_FALSE(m_tasks.QueryExecutionState(m_taskId));
    EXPECT_TRUE(m_tasks.OwnsExecutionReport(m_taskId, test::kTestInstanceId));
    EXPECT_FALSE(m_tasks.OwnsExecutionReport(m_taskId, GenerateUuidV4()));
    EXPECT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), test::kTestInstanceId)
    );
    EXPECT_FALSE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), GenerateUuidV4()));
    EXPECT_TRUE(WaitFor([this] { return m_tasks.Stop(); }));
}

TEST_F(TaskServiceLifecycleTest, PortExceptionsRetainFactsAndRetryUntilReportAcknowledged)
{
    m_throwQuery = true;
    m_throwCancel = true;
    m_throwReport = true;
    Launch();
    EXPECT_TRUE(m_tasks.CancelExecution(m_taskId, execution_contract::ExecutionCode::kCancelled));
    EXPECT_TRUE(m_tasks.CancelExecution(m_taskId, execution_contract::ExecutionCode::kCancelled));
    ASSERT_TRUE(WaitFor([this] { return m_queryAttempts >= 3 && m_reportAttempts >= 3 && m_cancelAttempts >= 3; }));
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);
    m_tail = {};
    m_queryDrained = true;
    ConfirmResult();
    EXPECT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), test::kTestInstanceId)
    );
    ASSERT_TRUE(WaitFor([this] { return ActiveInvocations(m_directory, test::kTestInstanceId) == 0; }));
    EXPECT_FALSE(m_tasks.Stop());
    ASSERT_TRUE(m_tasks.QueryExecutionState(m_taskId));
    m_acknowledged = true;
    ASSERT_TRUE(WaitFor([this] { return !m_tasks.QueryExecutionState(m_taskId); }));
    EXPECT_TRUE(m_tasks.Stop());
}

TEST_F(TaskServiceLifecycleTest, AlgorithmExitBeforeTransportRetainsCreditAndMergesOutOfOrderState)
{
    Launch();
    auto returned = State(execution_contract::ExecutionPhase::kReturned);
    returned.progress = execution_contract::ExecutionProgress{"solve", 2, 2, 2};
    ASSERT_TRUE(m_tasks.ReportExecutionState(returned));
    ASSERT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained)));
    auto old = State(execution_contract::ExecutionPhase::kAccepted);
    old.terminalCode = execution_contract::ExecutionCode::kCancelled;
    old.progress = execution_contract::ExecutionProgress{"prepare", 1, 2, 1};
    ASSERT_TRUE(m_tasks.ReportExecutionState(old));
    auto stale = old;
    stale.taskId = GenerateUuidV4();
    EXPECT_FALSE(m_tasks.ReportExecutionState(stale));
    const auto current = m_tasks.QueryExecutionState(m_taskId);
    if (!current) {
        FAIL() << "准确scope的执行事实缺失";
        return;
    }
    const auto& state = current.value();
    EXPECT_EQ(state.phase, execution_contract::ExecutionPhase::kReturned);
    EXPECT_EQ(state.terminalCode, execution_contract::ExecutionCode::kSucceeded);
    if (!state.progress) {
        FAIL() << "已报告的有序进度缺失";
        return;
    }
    EXPECT_EQ(state.progress.value().revision, 2U);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);
    EXPECT_FALSE(m_tasks.Stop());
    m_tail = {};
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 0U);
    ConfirmResult();
    m_acknowledged = true;
    EXPECT_TRUE(WaitFor([this] { return m_tasks.Stop(); }));
}

TEST_F(TaskServiceLifecycleTest, TransportExitDoesNotProveAlgorithmExitOrReturnCredit)
{
    Launch();
    m_tail = {};
    EXPECT_EQ(m_tasks.ActiveTaskCount(), 0U);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);
    EXPECT_FALSE(m_tasks.Stop());
    ASSERT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained)));
    ASSERT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained)));
    ConfirmResult();
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 0U);
    m_acknowledged = true;
    EXPECT_TRUE(WaitFor([this] { return m_tasks.Stop(); }));
}

TEST_F(TaskServiceLifecycleTest, DrainedAcknowledgementBeforeTransportTailRemainsValidAfterControlForgetsTheTask)
{
    Launch();
    ConfirmResult();
    m_acknowledged = true;
    ASSERT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), test::kTestInstanceId)
    );
    const auto beforeTail = m_tasks.QueryExecutionState(m_taskId);
    if (!beforeTail) {
        FAIL() << "通信尾部结束前必须保留本机任务状态";
        return;
    }
    EXPECT_EQ(beforeTail->phase, execution_contract::ExecutionPhase::kReturned);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);
    // 控制端已接管准确 Drained 并回收该任务；通信尾部再报告时它返回未知。
    m_acknowledged = false;
    m_tail = {};
    EXPECT_FALSE(m_tasks.QueryExecutionState(m_taskId));
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 0U);
    EXPECT_TRUE(m_tasks.Stop());
}

TEST(ExecutionObservationTest, OneBlockedPluginDoesNotOccupyAllObservationWorkers)
{
    PluginDirectory directory;
    const auto slowId = GenerateUuidV4();
    const auto fastId = GenerateUuidV4();
    auto command = PluginInstanceAdvertisement{};
    command.advertisement.definition = test::TestDescriptor();
    command.instanceId = slowId;
    command.instanceName = "慢实例";
    command.rpcEndpoint = "127.0.0.1:9201";
    ASSERT_TRUE(directory.RegisterPlugin(test::EnabledRegistration(command)).IsSuccess());
    command.instanceId = fastId;
    command.instanceName = "快实例";
    command.rpcEndpoint = "127.0.0.1:9202";
    ASSERT_TRUE(directory.RegisterPlugin(test::EnabledRegistration(command)).IsSuccess());
    std::vector<std::shared_ptr<NodeExecutionService::Task>> tails;
    PluginService plugins({}, directory);
    ASSERT_TRUE(plugins.Start());
    NodeExecutionService tasks({8, 8, 16, std::chrono::milliseconds(200)}, plugins);
    const auto nodeId = GenerateUuidV4();
    const auto controlId = GenerateUuidV4();
    tasks.ConfigureTasks(
        nodeId, [controlId] { return controlId; },
        [](const auto&, auto&) { return std::optional<execution_contract::ExecutionOutcome>{}; }
    );
    std::promise<void> slowEntered;
    auto slowReady = slowEntered.get_future();
    std::promise<void> fastEntered;
    auto fastReady = fastEntered.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    std::atomic<bool> slowSeen{false};
    std::atomic<bool> fastSeen{false};
    tasks.ConfigureLifecycle(
        [&](const node_execution::RuntimeToken& token, const std::string& id) {
            if (token.instanceId == slowId) {
                if (!slowSeen.exchange(true)) {
                    slowEntered.set_value();
                }
                released.wait();
            } else if (!fastSeen.exchange(true)) {
                fastEntered.set_value();
            }
            return std::optional<execution_contract::ExecutionState>{
                {id, execution_contract::ExecutionPhase::kDrained, execution_contract::ExecutionCode::kSucceeded, {}, {}
                }
            };
        },
        {}, [](auto, auto) { return true; }
    );
    ASSERT_TRUE(tasks.Start());
    const auto launch = [&](const std::string& pluginId) {
        auto invocation = test::TestInvocation("");
        const auto id = GenerateUuidV4();
        invocation.assignment.binding = {id, id, controlId, nodeId, pluginId};
        auto metadata = test::Assignment(invocation);
        auto prepared = tasks.PrepareTask(metadata, Deadline());
        if (!std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(prepared)) {
            ADD_FAILURE() << "正式任务准备失败";
            return id;
        }
        auto task = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(prepared));
        EXPECT_TRUE(tasks.PublishTask(task));
        auto fetched = tasks.FetchTask({task->Target().rpcEndpoint, pluginId}, Deadline());
        EXPECT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(fetched));
        EXPECT_TRUE(tasks.ConnectTask(id, pluginId));

        EXPECT_FALSE(Claim(tasks, metadata));
        task->RecordDelivery(
            {TaskDelivered{
                 PayloadEncoding::kProtobuf, 0, {metadata.selection.release, metadata.selection.operation, pluginId}
             },
             "已完整交付"}
        );
        tails.push_back(std::move(task));
        return id;
    };
    std::vector<std::string> ids;
    ids.push_back(launch(slowId));
    EXPECT_EQ(slowReady.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    ids.push_back(launch(slowId));
    ids.push_back(launch(slowId));
    ids.push_back(launch(slowId));
    ids.push_back(launch(fastId));
    EXPECT_EQ(fastReady.wait_for(std::chrono::milliseconds(500)), std::future_status::ready);
    tails.clear();
    // 结果确认和实际退出报告独立，包含已经被查询观察到退出的快实例。
    for (std::size_t index = 0; index < ids.size(); ++index) {
        const auto pluginId = index + 1 < ids.size() ? slowId : fastId;
        tasks.ReportTaskResult(
            ids[index], pluginId,
            {TaskDelivered{PayloadEncoding::kProtobuf, 0, {test::TestSelection().release, "echo.copy", pluginId}},
             "已完整交付"}
        );
        EXPECT_TRUE(tasks.ReportExecutionState(
            {ids[index],
             execution_contract::ExecutionPhase::kDrained,
             execution_contract::ExecutionCode::kSucceeded,
             {},
             {}}
        ));
    }
    // 主动报告可先确认退出，较早的查询仍借用端口；Stop 不得越过期限等待 Join。
    auto firstStop = std::async(std::launch::async, [&tasks] {
        return tasks.StopUntil(node_execution::TimePoint::clock::now() + std::chrono::milliseconds(30));
    });
    EXPECT_EQ(firstStop.wait_for(std::chrono::milliseconds(200)), std::future_status::ready);
    release.set_value();
    EXPECT_FALSE(firstStop.get());
    const auto deadline = node_execution::TimePoint::clock::now() + std::chrono::seconds(2);
    bool stopped = false;
    do {
        stopped = tasks.Stop();
        if (!stopped) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    } while (!stopped && node_execution::TimePoint::clock::now() < deadline);
    EXPECT_TRUE(stopped);
    EXPECT_EQ(tasks.ActiveTaskCount(), 0U);
    plugins.Stop();
}

class TaskSubscriptionTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_registration.instanceId = test::kTestInstanceId;
        m_registration.instanceName = "订阅实例";
        m_registration.rpcEndpoint = "127.0.0.1:9201";
        m_registration.advertisement.definition = test::TestDescriptor();
        m_registration.advertisement.definition.limits.maxRunning = 8;
        m_registration.advertisement.definition.limits.maxQueued = 8;
        ASSERT_TRUE(m_directory.RegisterPlugin(test::EnabledRegistration(m_registration)).IsSuccess());
        m_tasks.ConfigureTasks(
            m_node, [this] { return m_control; },
            [](const auto&, auto&) { return std::optional<execution_contract::ExecutionOutcome>{}; }
        );
        m_tasks.ConfigureLifecycle({}, {}, [](auto, auto) { return true; });
        ASSERT_TRUE(m_tasks.Start());
    }
    void TearDown() override
    {
        m_tasks.Close();
        for (const auto& task : m_owned) {
            const auto& metadata = task->Metadata();
            task->RecordDelivery(Report(*task));
            task->Complete(Report(*task));
            m_tasks.ReportTaskResult(metadata.binding.taskId, task->Target().instanceId, Report(*task));
            m_tasks.ReportExecutionState(
                {metadata.binding.taskId,
                 execution_contract::ExecutionPhase::kDrained,
                 ExecutionCode::kCancelled,
                 {},
                 {}},
                task->Target().instanceId
            );
        }
        m_owned.clear();
        EXPECT_TRUE(m_tasks.Stop());
    }
    std::shared_ptr<NodeExecutionService::Task> Prepare()
    {
        auto invocation = test::TestInvocation("{}");
        const auto id = GenerateUuidV4();
        invocation.assignment.binding = {id, id, m_control, m_node, test::kTestInstanceId};
        auto metadata = test::Assignment(invocation);
        auto prepared = m_tasks.PrepareTask(metadata, Deadline());
        if (const auto* failure = std::get_if<TaskReport>(&prepared)) {
            ADD_FAILURE() << failure->message;
            return {};
        }
        auto task = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(prepared));
        m_owned.push_back(task);
        return task;
    }
    node_execution::RuntimeToken Token() const { return {m_registration.rpcEndpoint, m_registration.instanceId}; }
    std::optional<execution_contract::ExecutionOutcome> Authorize(const NodeExecutionService::Task& task)
    {
        auto metadata = task.Metadata();

        return Claim(m_tasks, metadata);
    }
    TaskReport Report(const NodeExecutionService::Task& task) const
    {
        const auto& metadata = task.Metadata();
        return {
            TaskDelivered{
                PayloadEncoding::kProtobuf,
                2,
                {metadata.selection.release, metadata.selection.operation, task.Target().instanceId}
            },
            "结果已完整交付"
        };
    }
    using Delivery = NodeExecutionService::TaskDeliveryState;
    PluginDirectory m_directory;
    PluginService m_plugins{{}, m_directory};
    NodeExecutionService m_tasks{{8, 8, 16, std::chrono::milliseconds(50)}, m_plugins};
    PluginInstanceAdvertisement m_registration;
    std::vector<std::shared_ptr<NodeExecutionService::Task>> m_owned;
    std::string m_node = GenerateUuidV4();
    std::string m_control = GenerateUuidV4();
};

TEST_F(TaskSubscriptionTest, LostFetchResponseQueriesTheOriginalOfferWithoutTakingAnotherTask)
{
    auto first = Prepare();
    auto next = Prepare();
    ASSERT_TRUE(m_tasks.PublishTask(first));
    ASSERT_TRUE(m_tasks.PublishTask(next));
    const auto fetchId = GenerateUuidV4();
    auto offered = m_tasks.FetchTask(Token(), Deadline(), {}, fetchId);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
    bool pending = true;
    const auto recovered = m_tasks.QueryTaskOffer(Token(), fetchId, &pending);
    if (!recovered) {
        FAIL() << "原领取必须能查询已投递任务";
        return;
    }
    EXPECT_EQ(*recovered, first);
    EXPECT_FALSE(pending);
    EXPECT_EQ(m_tasks.QueryDelivery(next->Metadata().binding.taskId, test::kTestInstanceId), Delivery::kQueued);
    const auto queriedAgain = m_tasks.QueryTaskOffer(Token(), fetchId);
    if (!queriedAgain) {
        FAIL() << "重复查询不能丢失未连接的原任务";
        return;
    }
    EXPECT_EQ(*queriedAgain, first);
}

TEST_F(TaskSubscriptionTest, QueryOriginalWaitAtomicallyChangesFromPendingToTheSameOffer)
{
    const auto fetchId = GenerateUuidV4();
    auto wait = std::async(std::launch::async, [&] { return m_tasks.FetchTask(Token(), Deadline(), {}, fetchId); });
    const auto until = Deadline();
    while (m_tasks.WaitingFetchCount() == 0 && node_execution::TimePoint::clock::now() < until) {
        std::this_thread::yield();
    }
    ASSERT_EQ(m_tasks.WaitingFetchCount(), 1U);
    bool pending = false;
    EXPECT_FALSE(m_tasks.QueryTaskOffer(Token(), fetchId, &pending));
    EXPECT_TRUE(pending);
    EXPECT_FALSE(m_tasks.QueryTaskOffer(Token(), GenerateUuidV4(), &pending));
    EXPECT_FALSE(pending);
    auto task = Prepare();
    ASSERT_TRUE(m_tasks.PublishTask(task));
    auto offered = wait.get();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
    const auto recovered = m_tasks.QueryTaskOffer(Token(), fetchId, &pending);
    if (!recovered) {
        FAIL() << "原等待结束后必须查询同一领取任务";
        return;
    }
    EXPECT_EQ(*recovered, task);
    EXPECT_FALSE(pending);
}

TEST_F(TaskSubscriptionTest, ConnectedInputCannotBeReacquiredAndLostAuthorizationQueriesTheOneGrant)
{
    auto task = Prepare();
    const auto id = task->Metadata().binding.taskId;
    const auto fetchId = GenerateUuidV4();
    ASSERT_TRUE(m_tasks.PublishTask(task));
    auto offered = m_tasks.FetchTask(Token(), Deadline(), {}, fetchId);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
    ASSERT_TRUE(m_tasks.ConnectTask(id, test::kTestInstanceId));
    EXPECT_FALSE(m_tasks.QueryTaskOffer(Token(), fetchId));
    bool granted = true;
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId, &granted), Delivery::kReceiving);
    EXPECT_FALSE(granted);
    ASSERT_FALSE(Authorize(*task));
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId, &granted), Delivery::kAuthorized);
    EXPECT_TRUE(granted);
    EXPECT_TRUE(Authorize(*task));
    EXPECT_FALSE(m_tasks.QueryTaskOffer(Token(), fetchId));
    ASSERT_TRUE(m_tasks.CancelExecution(id, ExecutionCode::kCancelled));
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId, &granted), Delivery::kCancelled);
    EXPECT_TRUE(granted);
}

TEST_F(TaskSubscriptionTest, CancelledOrOldInstanceOfferIsNeverRecovered)
{
    auto task = Prepare();
    const auto fetchId = GenerateUuidV4();
    ASSERT_TRUE(m_tasks.PublishTask(task));
    auto offered = m_tasks.FetchTask(Token(), Deadline(), {}, fetchId);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
    auto wrong = Token();
    wrong.instanceId = GenerateUuidV4();
    EXPECT_FALSE(m_tasks.QueryTaskOffer(wrong, fetchId));
    wrong = Token();
    wrong.rpcEndpoint = "127.0.0.1:9999";
    EXPECT_FALSE(m_tasks.QueryTaskOffer(wrong, fetchId));
    ASSERT_TRUE(m_tasks.CancelExecution(task->Metadata().binding.taskId, ExecutionCode::kCancelled));
    EXPECT_FALSE(m_tasks.QueryTaskOffer(Token(), fetchId));
    bool granted = true;
    EXPECT_FALSE(m_tasks.QueryDelivery(task->Metadata().binding.taskId, GenerateUuidV4(), &granted));
    EXPECT_FALSE(granted);
}

TEST_F(TaskSubscriptionTest, PublishBeforeWaitingAndSingleExecutionAssignment)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    EXPECT_TRUE(Authorize(*task));
    EXPECT_TRUE(m_tasks.PublishTask(task));
    EXPECT_FALSE(m_tasks.PublishTask(task));
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kQueued);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().queued, 1U);
    auto fetched = m_tasks.FetchTask(Token(), Deadline());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(fetched));
    EXPECT_EQ(std::get<std::shared_ptr<NodeExecutionService::Task>>(fetched), task);
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kOffered);
    EXPECT_TRUE(Authorize(*task));
    EXPECT_TRUE(m_tasks.ConnectTask(id, test::kTestInstanceId));
    EXPECT_FALSE(m_tasks.ConnectTask(id, test::kTestInstanceId));
    auto wrongInstance = task->Metadata();

    wrongInstance.binding.pluginInstanceId = GenerateUuidV4();
    EXPECT_TRUE(Claim(m_tasks, wrongInstance));
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kReceiving);
    EXPECT_FALSE(Authorize(*task));
    EXPECT_TRUE(Authorize(*task));
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kAuthorized);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().executionClaimed, 1U);
    const auto metadata = m_tasks.QueryTask(id, test::kTestInstanceId);
    if (!metadata) {
        FAIL() << "已授权本机任务必须保留绑定元数据";
        return;
    }
    EXPECT_EQ(metadata->selection, task->Metadata().selection);
    EXPECT_EQ(metadata->inputSize, 2U);
    EXPECT_FALSE(m_tasks.QueryTask(id, GenerateUuidV4()));
}

TEST_F(TaskSubscriptionTest, OneWaitPerInstanceAndPublishingWakesTheOriginalWaiter)
{
    auto first = std::async(std::launch::async, [this] { return m_tasks.FetchTask(Token(), Deadline()); });
    const auto limit = Deadline();
    while (m_tasks.WaitingFetchCount() == 0 && node_execution::TimePoint::clock::now() < limit) {
        std::this_thread::yield();
    }
    ASSERT_EQ(m_tasks.WaitingFetchCount(), 1U);
    auto second = m_tasks.FetchTask(Token(), Deadline());
    ASSERT_TRUE(std::holds_alternative<execution_contract::ExecutionOutcome>(second));
    EXPECT_EQ(std::get<execution_contract::ExecutionOutcome>(second).Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(first.wait_for(std::chrono::milliseconds(5)), std::future_status::timeout);
    auto task = Prepare();
    ASSERT_TRUE(task);
    ASSERT_TRUE(m_tasks.PublishTask(task));
    ASSERT_EQ(first.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    auto fetched = first.get();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(fetched));
    EXPECT_EQ(std::get<std::shared_ptr<NodeExecutionService::Task>>(fetched), task);
}

TEST_F(TaskSubscriptionTest, ConcurrentClaimsNeverReturnTheSameTaskAndDisconnectDoesNotReplay)
{
    auto firstTask = Prepare();
    auto secondTask = Prepare();
    ASSERT_TRUE(firstTask && secondTask);
    ASSERT_TRUE(m_tasks.PublishTask(firstTask));
    ASSERT_TRUE(m_tasks.PublishTask(secondTask));
    auto first = std::async(std::launch::async, [this] { return m_tasks.FetchTask(Token(), Deadline()); });
    auto second = std::async(std::launch::async, [this] { return m_tasks.FetchTask(Token(), Deadline()); });
    auto a = first.get();
    auto b = second.get();
    if (const auto* busy = std::get_if<execution_contract::ExecutionOutcome>(&a)) {
        EXPECT_EQ(busy->Code(), ExecutionCode::kUnavailable);
        a = m_tasks.FetchTask(Token(), Deadline());
    }
    if (const auto* busy = std::get_if<execution_contract::ExecutionOutcome>(&b)) {
        EXPECT_EQ(busy->Code(), ExecutionCode::kUnavailable);
        b = m_tasks.FetchTask(Token(), Deadline());
    }
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(a));
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(b));
    EXPECT_NE(
        std::get<std::shared_ptr<NodeExecutionService::Task>>(a),
        std::get<std::shared_ptr<NodeExecutionService::Task>>(b)
    );
    auto empty = m_tasks.FetchTask(Token(), node_execution::TimePoint::clock::now() + std::chrono::milliseconds(5));
    ASSERT_TRUE(std::holds_alternative<execution_contract::ExecutionOutcome>(empty));
    EXPECT_EQ(std::get<execution_contract::ExecutionOutcome>(empty).Code(), ExecutionCode::kTimeout);
}

TEST_F(TaskSubscriptionTest, CancellationBeforeAuthorizationProvesNotStartedAndReleasesDeliveryOutsideLock)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    bool cancelled = false;
    ASSERT_TRUE(m_tasks.PublishTask(task, [&] {
        cancelled = true;
        EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kCancelled);
    }));
    ASSERT_TRUE(m_tasks.CancelExecution(id, ExecutionCode::kCancelled));
    EXPECT_TRUE(cancelled);
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kCancelled);
    EXPECT_TRUE(Authorize(*task));
    const auto state = m_tasks.QueryExecutionState(id);
    if (!state) {
        FAIL() << "取消后必须保留本机任务状态";
        return;
    }
    EXPECT_EQ(state->terminalCode, ExecutionCode::kCancelled);
    EXPECT_EQ(state->phase, execution_contract::ExecutionPhase::kReturned);
}

TEST_F(TaskSubscriptionTest, ResultAcknowledgmentIsIdempotentAndLateResultCannotReplaceCancellation)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.PublishTask(task));
    auto offered = m_tasks.FetchTask(Token(), Deadline());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
    ASSERT_TRUE(m_tasks.ConnectTask(id, test::kTestInstanceId));
    EXPECT_FALSE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, Report(*task)));
    ASSERT_FALSE(Authorize(*task));
    ASSERT_TRUE(m_tasks.CancelExecution(id, ExecutionCode::kCancelled));
    auto result = Report(*task);
    const auto cancelled = m_tasks.CaptureDeliverySnapshot();
    EXPECT_EQ(cancelled.cancelled, 1U);
    EXPECT_EQ(cancelled.executionClaimed, 1U);
    task->RecordDelivery(result);
    task->Complete(result);
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kCancelled);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().pendingConfirmations, 0U);
    ASSERT_TRUE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, result));
    EXPECT_TRUE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, result));
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kReported);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().pendingConfirmations, 0U);
    EXPECT_FALSE(m_tasks.ReportTaskResult(id, GenerateUuidV4(), result));
    ++std::get<TaskDelivered>(result.value).size;
    EXPECT_FALSE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, result));
    std::get<TaskDelivered>(result.value).encoding = PayloadEncoding::kJson;
    EXPECT_FALSE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, result));
    const auto state = m_tasks.QueryExecutionState(id);
    if (!state) {
        FAIL() << "结果确认后仍须保留尚未退出的本机任务状态";
        return;
    }
    EXPECT_EQ(state->terminalCode, ExecutionCode::kCancelled);
}

TEST_F(TaskSubscriptionTest, AuthorizeAndCancelRaceHaveOneConsistentWinner)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.PublishTask(task));
    auto offered = m_tasks.FetchTask(Token(), Deadline());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
    ASSERT_TRUE(m_tasks.ConnectTask(id, test::kTestInstanceId));
    std::promise<void> start;
    auto go = start.get_future().share();
    auto authorization = std::async(std::launch::async, [&] {
        go.wait();
        return Authorize(*task);
    });
    auto cancellation = std::async(std::launch::async, [&] {
        go.wait();
        return m_tasks.CancelExecution(id, ExecutionCode::kCancelled);
    });
    start.set_value();
    const auto failure = authorization.get();
    EXPECT_TRUE(cancellation.get());
    const auto delivery = m_tasks.QueryDelivery(id, test::kTestInstanceId);
    EXPECT_EQ(delivery, Delivery::kCancelled);
    const auto state = m_tasks.QueryExecutionState(id);
    if (!state) {
        FAIL() << "授权与取消竞争后必须保留本机任务状态";
        return;
    }
    EXPECT_EQ(
        state->phase,
        failure ? execution_contract::ExecutionPhase::kReturned : execution_contract::ExecutionPhase::kAccepted
    );
    EXPECT_TRUE(Authorize(*task));
    const auto afterRejectedAuthorization = m_tasks.QueryExecutionState(id);
    if (!afterRejectedAuthorization) {
        FAIL() << "重复授权拒绝不能提前删除取消任务";
        return;
    }
    EXPECT_EQ(afterRejectedAuthorization->terminalCode, ExecutionCode::kCancelled);
}

TEST_F(TaskSubscriptionTest, StoppingWakesLongPollAndOldInstanceCannotReceiveReplacementTasks)
{
    auto pending = std::async(std::launch::async, [this] {
        return m_tasks.FetchTask(Token(), node_execution::TimePoint::clock::now() + std::chrono::minutes(1));
    });
    m_tasks.Close();
    ASSERT_EQ(pending.wait_for(std::chrono::milliseconds(200)), std::future_status::ready);
    auto result = pending.get();
    ASSERT_TRUE(std::holds_alternative<execution_contract::ExecutionOutcome>(result));
    EXPECT_EQ(std::get<execution_contract::ExecutionOutcome>(result).Code(), ExecutionCode::kStopping);
    auto replaced = m_registration;
    replaced.instanceId = GenerateUuidV4();
    ASSERT_TRUE(m_directory.RegisterPlugin(test::EnabledRegistration(replaced)).IsSuccess());
    auto stale = m_tasks.FetchTask(Token(), Deadline());
    ASSERT_TRUE(std::holds_alternative<execution_contract::ExecutionOutcome>(stale));
    EXPECT_EQ(std::get<execution_contract::ExecutionOutcome>(stale).Code(), ExecutionCode::kInstanceMismatch);
}

TEST_F(TaskSubscriptionTest, AuthorizedDisconnectKeepsUnknownExecutionUntilExactDrainIsReported)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.PublishTask(task));
    {
        auto offered = m_tasks.FetchTask(Token(), Deadline());
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
        ASSERT_TRUE(m_tasks.ConnectTask(id, test::kTestInstanceId));
        ASSERT_FALSE(Authorize(*task));
    }
    auto broken = TaskReport::Failed(ExecutionCode::kTransportFailure, "结果传输失联", {}, {}, true);
    task->Complete(broken);
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kCancelled);
    EXPECT_FALSE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, broken));
    task.reset();
    m_owned.clear();
    EXPECT_FALSE(m_tasks.Stop());
    EXPECT_TRUE(m_tasks.QueryExecutionState(id));
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);
    ASSERT_TRUE(m_tasks.ReportExecutionState(
        {id, execution_contract::ExecutionPhase::kDrained, ExecutionCode::kTransportFailure, {}, {}},
        test::kTestInstanceId
    ));
    EXPECT_TRUE(m_tasks.Stop());
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 0U);
}

TEST_F(TaskSubscriptionTest, CancelledFetchReleasesItsWaitAndCannotConsumeTheQueuedTask)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.PublishTask(task));
    int checks = 0;
    auto cancelled = m_tasks.FetchTask(Token(), Deadline(), [&] { return ++checks == 2; });
    ASSERT_TRUE(std::holds_alternative<execution_contract::ExecutionOutcome>(cancelled));
    EXPECT_EQ(std::get<execution_contract::ExecutionOutcome>(cancelled).Code(), ExecutionCode::kCancelled);
    EXPECT_EQ(m_tasks.WaitingFetchCount(), 0U);
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kQueued);
    auto offered = m_tasks.FetchTask(Token(), Deadline());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
    EXPECT_EQ(std::get<std::shared_ptr<NodeExecutionService::Task>>(offered), task);
}

TEST_F(TaskSubscriptionTest, CancelQueryExceptionFailsClosedAndDoesNotLeakTheInstanceWait)
{
    auto cancelled = m_tasks.FetchTask(Token(), Deadline(), []() -> bool { throw std::runtime_error("取消查询失败"); });
    ASSERT_TRUE(std::holds_alternative<execution_contract::ExecutionOutcome>(cancelled));
    EXPECT_EQ(std::get<execution_contract::ExecutionOutcome>(cancelled).Code(), ExecutionCode::kCancelled);
    EXPECT_EQ(m_tasks.WaitingFetchCount(), 0U);
}

TEST_F(TaskSubscriptionTest, SyntheticCommunicationTimeoutCannotClaimCompleteResultDelivery)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.PublishTask(task));
    auto offered = m_tasks.FetchTask(Token(), Deadline());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
    ASSERT_TRUE(m_tasks.ConnectTask(id, test::kTestInstanceId));
    ASSERT_FALSE(Authorize(*task));
    const auto timeout = TaskReport::Failed(ExecutionCode::kTimeout, "本机通信期限已到", {}, {}, true);
    task->Complete(timeout);
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kCancelled);
    EXPECT_FALSE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, timeout));
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().pendingConfirmations, 0U);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().executionClaimed, 1U);
}

TEST_F(TaskSubscriptionTest, FinalResultConfirmationCollectsAlreadyDrainedAndAcknowledgedRecord)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.PublishTask(task));
    {
        auto offered = m_tasks.FetchTask(Token(), Deadline());
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
        ASSERT_TRUE(m_tasks.ConnectTask(id, test::kTestInstanceId));
        ASSERT_FALSE(Authorize(*task));
    }
    auto result = Report(*task);
    task->RecordDelivery(result);
    task->Complete(result);
    ASSERT_TRUE(m_tasks.ReportExecutionState(
        {id, execution_contract::ExecutionPhase::kDrained, ExecutionCode::kSucceeded, {}, {}}, test::kTestInstanceId
    ));
    task.reset();
    m_owned.clear();
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kResultReceived);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().pendingConfirmations, 1U);
    ASSERT_TRUE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, result));
    EXPECT_FALSE(m_tasks.QueryExecutionState(id));
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().pendingConfirmations, 0U);
    EXPECT_TRUE(m_tasks.Stop());
}

TEST_F(TaskSubscriptionTest, AbandonedPreparedTaskReturnsPermitReservationAndComputeCredit)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    EXPECT_EQ(m_tasks.ActiveTaskCount(), 1U);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);
    task.reset();
    m_owned.clear();
    EXPECT_EQ(m_tasks.ActiveTaskCount(), 0U);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 0U);
    EXPECT_FALSE(m_tasks.QueryExecutionState(id));
}

TEST_F(TaskSubscriptionTest, AdmissionRejectsBeforeInvalidOrOversizedInputCanConsumeAnotherReservation)
{
    for (std::size_t index = 0; index < m_tasks.MaxTaskCount(); ++index) {
        ASSERT_TRUE(Prepare());
    }
    execution_contract::ExecutionAssignment invalid;
    invalid.inputSize = 1024 * 1024 * 1024;
    const auto prepared = m_tasks.PrepareTask(invalid, Deadline());
    ASSERT_TRUE(std::holds_alternative<TaskReport>(prepared));
    const auto& rejected = std::get<TaskReport>(prepared);
    EXPECT_EQ(rejected.Code(), ExecutionCode::kUnavailable);
    EXPECT_TRUE(rejected.WasNotStarted());
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), m_tasks.MaxTaskCount());
}

TEST_F(TaskSubscriptionTest, ThrowingDeliveryCancellationStillKeepsOwnershipUntilTheLastTaskHandle)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.PublishTask(task, [] { throw std::runtime_error("模拟取消通知异常"); }));
    EXPECT_TRUE(m_tasks.CancelExecution(id, ExecutionCode::kCancelled));
    EXPECT_EQ(m_tasks.ActiveTaskCount(), 1U);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);
    task.reset();
    m_owned.clear();
    EXPECT_EQ(m_tasks.ActiveTaskCount(), 0U);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 0U);
}

TEST_F(TaskSubscriptionTest, CompleteResultOwnershipSurvivesLossOfItsTransportAcknowledgement)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.PublishTask(task));
    auto offered = m_tasks.FetchTask(Token(), Deadline());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
    ASSERT_TRUE(m_tasks.ConnectTask(id, test::kTestInstanceId));
    ASSERT_FALSE(Authorize(*task));
    auto delivered = Report(*task);
    task->RecordDelivery(delivered);
    task->Complete(TaskReport::Failed(ExecutionCode::kTransportFailure, "完整接收后的ACK失联", {}, {}, true));
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kResultReceived);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().pendingConfirmations, 1U);
    const auto state = m_tasks.QueryExecutionState(id);
    if (!state) {
        FAIL() << "完整接管未确认前必须保留本机任务状态";
        return;
    }
    EXPECT_EQ(state->terminalCode, ExecutionCode::kSucceeded);
    EXPECT_TRUE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, delivered));
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kReported);
}

TEST_F(TaskSubscriptionTest, LateResultAfterObservedCancellationCannotRevivePendingConfirmation)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.PublishTask(task));
    {
        auto offered = m_tasks.FetchTask(Token(), Deadline());
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
        ASSERT_TRUE(m_tasks.ConnectTask(id, test::kTestInstanceId));
        ASSERT_FALSE(Authorize(*task));
    }
    ASSERT_TRUE(m_tasks.CancelExecution(id, ExecutionCode::kCancelled));
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kCancelled);
    task->RecordDelivery(Report(*task));
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kCancelled);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().pendingConfirmations, 0U);
    const auto state = m_tasks.QueryExecutionState(id);
    if (!state) {
        FAIL() << "迟到结果不能删除尚未退出的取消任务";
        return;
    }
    EXPECT_EQ(state->terminalCode, ExecutionCode::kCancelled);
    ASSERT_TRUE(m_tasks.ReportExecutionState(
        {id, execution_contract::ExecutionPhase::kDrained, ExecutionCode::kSucceeded, {}, {}}, test::kTestInstanceId
    ));
    task.reset();
    m_owned.clear();
    EXPECT_TRUE(m_tasks.Stop());
    EXPECT_FALSE(m_tasks.QueryExecutionState(id));
}

TEST_F(TaskSubscriptionTest, ClassifiedFailureRequiresExactOriginalCodeAndLastConfirmationCollectsRealDrain)
{
    for (const auto code : {ExecutionCode::kInstanceMismatch, ExecutionCode::kTransportFailure}) {
        ASSERT_TRUE(m_directory.RegisterPlugin(test::EnabledRegistration(m_registration)).IsSuccess());
        auto task = Prepare();
        ASSERT_TRUE(task);
        const auto id = task->Metadata().binding.taskId;
        ASSERT_TRUE(m_tasks.PublishTask(task));
        {
            auto offered = m_tasks.FetchTask(Token(), Deadline());
            ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
            ASSERT_TRUE(m_tasks.ConnectTask(id, test::kTestInstanceId));
            ASSERT_FALSE(Authorize(*task));
        }
        const auto original = TaskReport::Failed(code, "原算法错误", "原诊断", 17, true);
        const auto delivered = task->ClassifyFailure(original);
        ASSERT_EQ(delivered.Code(), ExecutionCode::kUnavailable);
        task->RecordDelivery(delivered);
        task->Complete(delivered);
        // 模拟旧观察快照或停止在完整接管后请求取消；它不能提前放弃结果确认。
        ASSERT_TRUE(m_tasks.CancelExecution(id, ExecutionCode::kCancelled));
        EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kResultReceived);
        EXPECT_FALSE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, delivered));
        auto altered = original;
        std::get<execution_contract::ExecutionFailure>(altered.value).code = ExecutionCode::kInternal;
        EXPECT_FALSE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, altered));
        altered = original;
        altered.message = "不同错误";
        EXPECT_FALSE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, altered));
        altered = original;
        std::get<execution_contract::ExecutionFailure>(altered.value).diagnostics = "不同诊断";
        EXPECT_FALSE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, altered));
        altered = original;
        std::get<execution_contract::ExecutionFailure>(altered.value).externalCode = 18;
        EXPECT_FALSE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, altered));
        altered = original;
        std::get<execution_contract::ExecutionFailure>(altered.value).fact =
            execution_contract::ExecutionFact::kUnspecified;
        EXPECT_FALSE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, altered));
        EXPECT_FALSE(m_tasks.ReportTaskResult(id, GenerateUuidV4(), original));
        ASSERT_TRUE(m_tasks.ReportExecutionState(
            {id, execution_contract::ExecutionPhase::kDrained, ExecutionCode::kUnavailable, {}, {}},
            test::kTestInstanceId
        ));
        task.reset();
        m_owned.clear();
        EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kResultReceived);
        EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().pendingConfirmations, 1U);
        ASSERT_TRUE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, original));
        EXPECT_FALSE(m_tasks.QueryExecutionState(id));
        EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().pendingConfirmations, 0U);
    }
    EXPECT_TRUE(m_tasks.Stop());
}

TEST_F(TaskSubscriptionTest, FailureCodeWithoutRecordedClassificationCannotConfirmDifferentDeliveredCode)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.PublishTask(task));
    {
        auto offered = m_tasks.FetchTask(Token(), Deadline());
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
        ASSERT_TRUE(m_tasks.ConnectTask(id, test::kTestInstanceId));
        ASSERT_FALSE(Authorize(*task));
    }
    const auto original = TaskReport::Failed(ExecutionCode::kInstanceMismatch, "原算法错误", "原诊断", 17, true);
    auto delivered = original;
    std::get<execution_contract::ExecutionFailure>(delivered.value).code = ExecutionCode::kUnavailable;
    task->RecordDelivery(delivered);
    task->Complete(delivered);
    EXPECT_FALSE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, original));
    EXPECT_TRUE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, delivered));
    ASSERT_TRUE(m_tasks.ReportExecutionState(
        {id, execution_contract::ExecutionPhase::kDrained, ExecutionCode::kUnavailable, {}, {}}, test::kTestInstanceId
    ));
    task.reset();
    m_owned.clear();
    EXPECT_TRUE(m_tasks.Stop());
}

TEST_F(TaskSubscriptionTest, ClassifiedFailureConfirmationCannotReviveCancelledBusinessOutcome)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.PublishTask(task));
    {
        auto offered = m_tasks.FetchTask(Token(), Deadline());
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
        ASSERT_TRUE(m_tasks.ConnectTask(id, test::kTestInstanceId));
        ASSERT_FALSE(Authorize(*task));
    }
    const auto original = TaskReport::Failed(ExecutionCode::kInstanceMismatch, "原算法错误", "原诊断", 17, true);
    const auto delivered = task->ClassifyFailure(original);
    ASSERT_TRUE(m_tasks.CancelExecution(id, ExecutionCode::kCancelled));
    task->RecordDelivery(delivered);
    task->Complete(delivered);
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kCancelled);
    ASSERT_TRUE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, original));
    const auto state = m_tasks.QueryExecutionState(id);
    if (!state) {
        FAIL() << "改写错误确认后必须保留尚未退出的取消任务";
        return;
    }
    EXPECT_EQ(state->terminalCode, ExecutionCode::kCancelled);
    ASSERT_TRUE(m_tasks.ReportExecutionState(
        {id, execution_contract::ExecutionPhase::kDrained, ExecutionCode::kUnavailable, {}, {}}, test::kTestInstanceId
    ));
    task.reset();
    m_owned.clear();
    EXPECT_TRUE(m_tasks.Stop());
    EXPECT_FALSE(m_tasks.QueryExecutionState(id));
}

TEST(ExecutionControlChannelsTest, CurrentInstanceReuseAndRetirementPreserveBorrowedOwnership)
{
    ExecutionControlChannels channels;
    const std::string endpoint = "127.0.0.1:9201";
    const auto id = GenerateUuidV4();
    auto first = channels.Acquire(endpoint, id, [] { return true; });
    auto reused = channels.Acquire(endpoint, id, [] { return true; });
    EXPECT_EQ(first, reused);
    const auto borrowed = std::weak_ptr<ExecutionControlClient>(first);
    channels.Retire(endpoint, id);
    auto replacement = channels.Acquire(endpoint, GenerateUuidV4(), [] { return true; });
    EXPECT_NE(first, replacement);
    EXPECT_FALSE(borrowed.expired());
    first.reset();
    reused.reset();
    EXPECT_TRUE(borrowed.expired());
    auto stale = channels.Acquire(endpoint, id, [] { return false; });
    auto anotherStale = channels.Acquire(endpoint, id, [] { return false; });
    EXPECT_NE(stale, anotherStale);
}

}  // namespace
}  // namespace dcp

/**
 * @file NodeExecutionServiceTest.cpp
 * @brief Worker 同步计算与容量门禁测试
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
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
#include "support/PluginRegistrationTestSupport.h"
#include "support/ScopeExit.h"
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
        registration.advertisement = test::TestDescriptor();
        ASSERT_TRUE(dcp::test::RegisterPlugin(m_directory, test::EnabledRegistration(registration)).IsSuccess());
        m_taskId = GenerateUuidV4();
        m_nodeId = GenerateUuidV4();
        m_controlId = GenerateUuidV4();
        m_tasks.ConfigureTasks(
            m_nodeId,
            [this] {
                std::string controlId;
                std::function<void()> afterRead;
                {
                    std::lock_guard<std::mutex> lock(m_controlMutex);
                    controlId = m_controlId;
                    afterRead = m_afterControlRead;
                }
                if (afterRead) {
                    afterRead();
                }
                return controlId;
            },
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
                if (std::this_thread::get_id() == m_testThread) {
                    ++m_inlineReportAttempts;
                }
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
            m_tasks.PrepareTask(m_authorization, 0, node_execution::TimePoint::clock::now() + std::chrono::seconds(10));
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(prepared));
        auto task = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(prepared));
        ASSERT_TRUE(m_tasks.BeginDelivery(task));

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

    void ReplaceControl(std::string controlId)
    {
        std::lock_guard<std::mutex> lock(m_controlMutex);
        m_controlId = std::move(controlId);
    }

    void AfterControlRead(std::function<void()> afterRead)
    {
        std::lock_guard<std::mutex> lock(m_controlMutex);
        m_afterControlRead = std::move(afterRead);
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
    std::mutex m_controlMutex;
    std::function<void()> m_afterControlRead;
    execution_contract::ExecutionAssignment m_authorization;
    std::function<void()> m_tail;
    std::atomic<int> m_queryAttempts{0};
    std::atomic<int> m_cancelAttempts{0};
    std::atomic<int> m_reportAttempts{0};
    const std::thread::id m_testThread = std::this_thread::get_id();
    int m_inlineReportAttempts = 0;
    std::atomic<bool> m_queryDrained{false};
    std::atomic<bool> m_acknowledged{false};
    bool m_throwQuery = false;
    bool m_throwCancel = false;
    bool m_throwReport = false;
    PluginDirectory m_directory;
    PluginService m_plugins{{}, m_directory};
    NodeExecutionService m_tasks{{4, 16, std::chrono::milliseconds(30)}, m_plugins};
};

TEST_F(TaskServiceLifecycleTest, MaximumStopDeadlineRetainsTaskUntilAllExitFactsArrive)
{
    Launch();
    auto stopped =
        std::async(std::launch::async, [this] { return m_tasks.StopUntil(node_execution::TimePoint::max()); });
    EXPECT_EQ(stopped.wait_for(std::chrono::milliseconds(10)), std::future_status::timeout);
    m_acknowledged = true;
    m_queryDrained = true;
    ConfirmResult();
    EXPECT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), test::kTestInstanceId)
    );
    EXPECT_EQ(stopped.wait_for(std::chrono::milliseconds(10)), std::future_status::timeout);
    m_tail = {};
    EXPECT_EQ(stopped.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_TRUE(stopped.get());
}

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
    const auto attempts = m_inlineReportAttempts;
    m_tail = {};
    EXPECT_EQ(m_inlineReportAttempts, attempts + 1);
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
    // 控制端已接管准确 Drained 并回收该任务；后续通信排空只处理本机记录。
    m_acknowledged = false;
    const auto attempts = m_inlineReportAttempts;
    m_tail = {};
    EXPECT_EQ(m_inlineReportAttempts, attempts);
    EXPECT_FALSE(m_tasks.QueryExecutionState(m_taskId));
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 0U);
    EXPECT_TRUE(m_tasks.Stop());
}

TEST_F(TaskServiceLifecycleTest, ConfirmedControlReplacementRetiresFullyDrainedTaskWithoutOldAcknowledgement)
{
    Launch();
    ConfirmResult();
    m_tail = {};
    ASSERT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), test::kTestInstanceId)
    );
    ASSERT_TRUE(m_tasks.QueryExecutionState(m_taskId));
    ReplaceControl(GenerateUuidV4());
    ASSERT_TRUE(WaitFor([this] { return !m_tasks.QueryExecutionState(m_taskId); }));
    EXPECT_FALSE(m_acknowledged);
    EXPECT_TRUE(m_tasks.OwnsExecutionReport(m_taskId, test::kTestInstanceId));
    EXPECT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), test::kTestInstanceId)
    );
    EXPECT_FALSE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), GenerateUuidV4()));
    EXPECT_TRUE(m_tasks.Stop());
}

TEST_F(TaskServiceLifecycleTest, ControlReplacementCannotReleaseUnknownExecution)
{
    Launch();
    ConfirmResult();
    m_tail = {};
    ReplaceControl(GenerateUuidV4());
    auto samples = std::make_shared<std::atomic<int>>(0);
    AfterControlRead([samples] { ++*samples; });
    ASSERT_TRUE(WaitFor([samples] { return samples->load() != 0; }));
    EXPECT_TRUE(m_tasks.QueryExecutionState(m_taskId));
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);
    EXPECT_FALSE(m_tasks.Stop());
    ASSERT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), test::kTestInstanceId)
    );
    EXPECT_TRUE(WaitFor([this] { return m_tasks.Stop(); }));
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 0U);
    EXPECT_FALSE(m_acknowledged);
}

TEST_F(TaskServiceLifecycleTest, ControlReplacementStillRequiresResultConfirmationAndPluginExitReport)
{
    Launch();
    m_tail = {};
    m_queryDrained = true;
    ASSERT_TRUE(WaitFor([this] { return ActiveInvocations(m_directory, test::kTestInstanceId) == 0; }));
    ReplaceControl(GenerateUuidV4());
    auto samples = std::make_shared<std::atomic<int>>(0);
    AfterControlRead([samples] { ++*samples; });
    ASSERT_TRUE(WaitFor([samples] { return samples->load() != 0; }));
    EXPECT_TRUE(m_tasks.QueryExecutionState(m_taskId));
    EXPECT_FALSE(m_tasks.Stop());
    ASSERT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), test::kTestInstanceId)
    );
    EXPECT_TRUE(m_tasks.QueryExecutionState(m_taskId));
    ConfirmResult();
    EXPECT_TRUE(WaitFor([this] { return m_tasks.Stop(); }));
    EXPECT_FALSE(m_acknowledged);
}

TEST_F(TaskServiceLifecycleTest, MissingControlIdentityDoesNotRetireFullyDrainedTask)
{
    Launch();
    ConfirmResult();
    m_tail = {};
    ASSERT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), test::kTestInstanceId)
    );
    ReplaceControl({});
    auto samples = std::make_shared<std::atomic<int>>(0);
    AfterControlRead([samples] { ++*samples; });
    ASSERT_TRUE(WaitFor([samples] { return samples->load() != 0; }));
    EXPECT_TRUE(m_tasks.QueryExecutionState(m_taskId));
    EXPECT_FALSE(m_tasks.Stop());
    m_acknowledged = true;
    EXPECT_TRUE(WaitFor([this] { return m_tasks.Stop(); }));
}

TEST_F(TaskServiceLifecycleTest, LateControlSampleCannotRetireTaskAdmittedByNewControl)
{
    Launch();
    auto sampled = std::make_shared<std::promise<void>>();
    auto sampledFuture = sampled->get_future();
    auto release = std::make_shared<std::promise<void>>();
    auto released = release->get_future().share();
    auto blockNext = std::make_shared<std::atomic<bool>>(true);
    AfterControlRead([sampled, released, blockNext] {
        if (blockNext->exchange(false)) {
            sampled->set_value();
            released.wait();
        }
    });
    test::ScopeExit releaseSample([release] { release->set_value(); });
    ASSERT_EQ(sampledFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto nextControl = GenerateUuidV4();
    ReplaceControl(nextControl);
    ConfirmResult();
    m_tail = {};
    ASSERT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), test::kTestInstanceId)
    );

    auto nextAssignment = m_authorization;
    const auto nextTaskId = GenerateUuidV4();
    nextAssignment.binding.taskId = nextTaskId;
    nextAssignment.binding.rootTaskId = nextTaskId;
    nextAssignment.binding.controlInstanceId = nextControl;
    test::ScopeExit finishNext([this, nextTaskId] {
        m_acknowledged = true;
        m_tasks.CancelExecution(nextTaskId, ExecutionCode::kCancelled);
        auto state = State(execution_contract::ExecutionPhase::kDrained);
        state.taskId = nextTaskId;
        m_tasks.ReportExecutionState(state, test::kTestInstanceId);
    });
    auto prepared = m_tasks.PrepareTask(nextAssignment, 0, Deadline());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(prepared));
    auto task = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(prepared));
    ASSERT_TRUE(m_tasks.BeginDelivery(task));
    ASSERT_FALSE(Claim(m_tasks, nextAssignment));
    const TaskReport result{
        TaskDelivered{
            PayloadEncoding::kProtobuf,
            0,
            {nextAssignment.selection.release, nextAssignment.selection.operation, test::kTestInstanceId}
        },
        "新控制任务完整交付"
    };
    task->RecordDelivery(result);
    ASSERT_TRUE(m_tasks.ReportTaskResult(nextTaskId, test::kTestInstanceId, result));
    auto nextState = State(execution_contract::ExecutionPhase::kDrained);
    nextState.taskId = nextTaskId;
    ASSERT_TRUE(m_tasks.ReportExecutionState(nextState, test::kTestInstanceId));
    task.reset();
    releaseSample.Run();
    ASSERT_TRUE(WaitFor([this] { return !m_tasks.QueryExecutionState(m_taskId); }));
    EXPECT_TRUE(m_tasks.QueryExecutionState(nextTaskId));
    EXPECT_FALSE(m_acknowledged);
    m_acknowledged = true;
    ASSERT_TRUE(WaitFor([this, &nextTaskId] { return !m_tasks.QueryExecutionState(nextTaskId); }));
    EXPECT_TRUE(m_tasks.Stop());
}

TEST(ExecutionObservationTest, OneBlockedPluginDoesNotOccupyAllObservationWorkers)
{
    PluginDirectory directory;
    const auto slowId = GenerateUuidV4();
    const auto fastId = GenerateUuidV4();
    auto command = PluginInstanceAdvertisement{};
    command.advertisement = test::TestDescriptor();
    command.instanceId = slowId;
    command.instanceName = "慢实例";
    command.rpcEndpoint = "127.0.0.1:9201";
    ASSERT_TRUE(dcp::test::RegisterPlugin(directory, test::EnabledRegistration(command)).IsSuccess());
    command.instanceId = fastId;
    command.instanceName = "快实例";
    command.rpcEndpoint = "127.0.0.1:9202";
    ASSERT_TRUE(dcp::test::RegisterPlugin(directory, test::EnabledRegistration(command)).IsSuccess());
    std::vector<std::shared_ptr<NodeExecutionService::Task>> tails;
    PluginService plugins({}, directory);
    ASSERT_TRUE(plugins.Start());
    NodeExecutionService tasks({8, 16, std::chrono::milliseconds(200)}, plugins);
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
    test::ScopeExit releaseFirstQuery([&release] { release.set_value(); });
    std::promise<void> releasePending;
    auto pendingReleased = releasePending.get_future().share();
    test::ScopeExit releasePendingQuery([&releasePending] { releasePending.set_value(); });
    std::promise<void> nextSlowEntered;
    auto nextSlowReady = nextSlowEntered.get_future();
    std::mutex queriesMutex;
    std::vector<std::string> slowQueries;
    std::atomic<bool> slowSeen{false};
    std::atomic<bool> nextSlowSeen{false};
    std::atomic<bool> fastSeen{false};
    tasks.ConfigureLifecycle(
        [&](const node_execution::RuntimeToken& token, const std::string& id) {
            if (token.instanceId == slowId) {
                {
                    std::lock_guard<std::mutex> lock(queriesMutex);
                    slowQueries.push_back(id);
                }
                if (!slowSeen.exchange(true)) {
                    slowEntered.set_value();
                    released.wait();
                } else {
                    if (!nextSlowSeen.exchange(true)) {
                        nextSlowEntered.set_value();
                    }
                    pendingReleased.wait();
                }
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
        auto prepared = tasks.PrepareTask(metadata, invocation.input.ByteSize(), Deadline());
        if (!std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(prepared)) {
            ADD_FAILURE() << "正式任务准备失败";
            return id;
        }
        auto task = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(prepared));
        EXPECT_TRUE(tasks.BeginDelivery(task));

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
    releaseFirstQuery.Run();
    EXPECT_EQ(nextSlowReady.wait_for(std::chrono::milliseconds(500)), std::future_status::ready);
    {
        std::lock_guard<std::mutex> lock(queriesMutex);
        EXPECT_GE(slowQueries.size(), 2U);
        if (slowQueries.size() >= 2) {
            EXPECT_EQ(slowQueries[1], std::min({ids[1], ids[2], ids[3]}));
        }
    }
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
    releasePendingQuery.Run();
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

TEST(TaskPreparationTest, StandardAndNonStandardPortExceptionsReturnFailureWithoutPublishingOrLeakingCredit)
{
    for (const bool standardException : {false, true}) {
        // 1/2 分别是控制确认前/后的代次读取，0 是控制绑定确认端口。
        for (const int failingControlRead : {0, 1, 2}) {
            SCOPED_TRACE(standardException);
            SCOPED_TRACE(failingControlRead);
            PluginDirectory directory;
            PluginService plugins({}, directory);
            PluginInstanceAdvertisement registration;
            registration.instanceId = test::kTestInstanceId;
            registration.instanceName = "准备失败回滚测试";
            registration.rpcEndpoint = "127.0.0.1:9201";
            registration.advertisement = test::TestDescriptor();
            ASSERT_TRUE(dcp::test::RegisterPlugin(directory, test::EnabledRegistration(registration)).IsSuccess());
            NodeExecutionService tasks({1, 1, std::chrono::milliseconds(50)}, plugins);
            const auto nodeId = GenerateUuidV4();
            const auto controlId = GenerateUuidV4();
            bool fail = true;
            int controlReads = 0;
            const auto throwFailure = [standardException] {
                if (standardException) {
                    throw std::runtime_error("准备端口标准异常");
                }
                throw 7;
            };
            tasks.ConfigureTasks(
                nodeId,
                [&] {
                    if (fail && ++controlReads == failingControlRead) {
                        throwFailure();
                    }
                    return controlId;
                },
                [&](const auto&, auto&) -> std::optional<execution_contract::ExecutionOutcome> {
                    if (fail && failingControlRead == 0) {
                        throwFailure();
                    }
                    return std::nullopt;
                }
            );
            tasks.ConfigureLifecycle({}, {}, [](const auto&, const auto&) { return true; });
            ASSERT_TRUE(tasks.Start());
            auto invocation = test::TestInvocation("{}");
            const auto taskId = GenerateUuidV4();
            invocation.assignment.binding = {taskId, taskId, controlId, nodeId, test::kTestInstanceId};
            std::variant<std::shared_ptr<NodeExecutionService::Task>, TaskReport> prepared;
            EXPECT_NO_THROW(
                prepared = tasks.PrepareTask(invocation.assignment, invocation.input.ByteSize(), Deadline())
            );
            ASSERT_TRUE(std::holds_alternative<TaskReport>(prepared));
            const auto& failure = std::get<TaskReport>(prepared);
            EXPECT_EQ(failure.Code(), ExecutionCode::kInternal);
            EXPECT_TRUE(failure.WasNotStarted());
            EXPECT_EQ(tasks.ActiveTaskCount(), 0U);
            EXPECT_EQ(ActiveInvocations(directory, test::kTestInstanceId), 0U);
            EXPECT_FALSE(tasks.QueryTask(taskId, test::kTestInstanceId));
            EXPECT_FALSE(tasks.QueryExecutionState(taskId));
            EXPECT_EQ(tasks.CaptureDeliverySnapshot().prepared, 0U);
            // 同一 taskId 可重新准备，证明没有遗留记录、会话或 Compute 槽。
            fail = false;
            prepared = tasks.PrepareTask(invocation.assignment, invocation.input.ByteSize(), Deadline());
            ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(prepared));
            auto task = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(prepared));
            EXPECT_EQ(tasks.ActiveTaskCount(), 1U);
            EXPECT_EQ(ActiveInvocations(directory, test::kTestInstanceId), 1U);
            task.reset();
            EXPECT_EQ(tasks.ActiveTaskCount(), 0U);
            EXPECT_EQ(ActiveInvocations(directory, test::kTestInstanceId), 0U);
            EXPECT_FALSE(tasks.QueryExecutionState(taskId));
            EXPECT_TRUE(tasks.Stop());
        }
    }
}

TEST(TaskPreparationTest, ShutdownDuringControlConfirmationRejectsBeforePublishingTheTask)
{
    PluginDirectory directory;
    PluginService plugins({}, directory);
    PluginInstanceAdvertisement registration;
    registration.instanceId = test::kTestInstanceId;
    registration.instanceName = "准备提交关闭测试";
    registration.rpcEndpoint = "127.0.0.1:9201";
    registration.advertisement = test::TestDescriptor();
    ASSERT_TRUE(dcp::test::RegisterPlugin(directory, test::EnabledRegistration(registration)).IsSuccess());
    NodeExecutionService tasks({1, 1, std::chrono::milliseconds(50)}, plugins);
    const auto nodeId = GenerateUuidV4();
    const auto controlId = GenerateUuidV4();
    tasks.ConfigureTasks(
        nodeId, [controlId] { return controlId; },
        [&](const auto&, auto&) -> std::optional<execution_contract::ExecutionOutcome> {
            tasks.Close();
            return std::nullopt;
        }
    );
    ASSERT_TRUE(tasks.Start());
    auto invocation = test::TestInvocation("{}");
    const auto taskId = GenerateUuidV4();
    invocation.assignment.binding = {taskId, taskId, controlId, nodeId, test::kTestInstanceId};
    const auto prepared = tasks.PrepareTask(invocation.assignment, invocation.input.ByteSize(), Deadline());
    ASSERT_TRUE(std::holds_alternative<TaskReport>(prepared));
    EXPECT_EQ(std::get<TaskReport>(prepared).Code(), ExecutionCode::kUnavailable);
    EXPECT_TRUE(std::get<TaskReport>(prepared).WasNotStarted());
    EXPECT_FALSE(tasks.QueryExecutionState(taskId));
    EXPECT_EQ(tasks.ActiveTaskCount(), 0U);
    EXPECT_EQ(ActiveInvocations(directory, test::kTestInstanceId), 0U);
    EXPECT_TRUE(tasks.Stop());
}

class TaskDeliveryTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_registration.instanceId = test::kTestInstanceId;
        m_registration.instanceName = "直接交付实例";
        m_registration.rpcEndpoint = "127.0.0.1:9201";
        m_registration.advertisement = test::TestDescriptor();
        m_registration.advertisement.publishedLimits.maxActiveExecutions = 8;
        m_registration.advertisement.publishedLimits.maxQueuedTasks = 8;
        ASSERT_TRUE(dcp::test::RegisterPlugin(m_directory, test::EnabledRegistration(m_registration)).IsSuccess());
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
        auto prepared = m_tasks.PrepareTask(metadata, invocation.input.ByteSize(), Deadline());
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
    NodeExecutionService m_tasks{{8, 16, std::chrono::milliseconds(50)}, m_plugins};
    PluginInstanceAdvertisement m_registration;
    std::vector<std::shared_ptr<NodeExecutionService::Task>> m_owned;
    std::string m_node = GenerateUuidV4();
    std::string m_control = GenerateUuidV4();
};

TEST_F(TaskDeliveryTest, LostAuthorizationQueriesTheOneGrantWithoutReplayingDelivery)
{
    auto task = Prepare();
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.BeginDelivery(task));

    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kReceiving);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().executionClaimed, 0U);
    ASSERT_FALSE(Authorize(*task));
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kAuthorized);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().executionClaimed, 1U);
    EXPECT_TRUE(Authorize(*task));
    ASSERT_TRUE(m_tasks.CancelExecution(id, ExecutionCode::kCancelled));
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kCancelled);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().executionClaimed, 1U);
}

TEST_F(TaskDeliveryTest, DirectDeliveryStartsOnceBeforeTheOneExecutionGrant)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    EXPECT_TRUE(Authorize(*task));
    EXPECT_TRUE(m_tasks.BeginDelivery(task));
    EXPECT_FALSE(m_tasks.BeginDelivery(task));
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kReceiving);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().receiving, 1U);
    auto wrongInstance = task->Metadata();
    wrongInstance.binding.pluginInstanceId = GenerateUuidV4();
    EXPECT_TRUE(Claim(m_tasks, wrongInstance));
    EXPECT_FALSE(Authorize(*task));
    EXPECT_TRUE(Authorize(*task));
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kAuthorized);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().executionClaimed, 1U);
    const auto metadata = m_tasks.QueryTask(id, test::kTestInstanceId);
    if (!metadata) {
        FAIL() << "已授权任务必须保留准确下发元数据";
        return;
    }
    EXPECT_EQ(metadata->selection, task->Metadata().selection);
    EXPECT_EQ(task->Contract().request.inputSize, std::optional<std::size_t>{2});
    EXPECT_EQ(task->Contract().request.maxResultSize, m_registration.advertisement.publishedLimits.maxResultBytes);
    EXPECT_FALSE(m_tasks.QueryTask(id, GenerateUuidV4()));
    EXPECT_EQ(metadata->selection.release, task->Metadata().selection.release);
    EXPECT_EQ(metadata->selection.operation, task->Metadata().selection.operation);
    EXPECT_EQ(metadata->requestId, task->Metadata().requestId);
    EXPECT_EQ(metadata->binding.taskId, task->Metadata().binding.taskId);
    EXPECT_EQ(metadata->binding.rootTaskId, task->Metadata().binding.rootTaskId);
    EXPECT_EQ(metadata->binding.controlInstanceId, task->Metadata().binding.controlInstanceId);
    EXPECT_EQ(metadata->binding.nodeInstanceId, task->Metadata().binding.nodeInstanceId);
    EXPECT_EQ(metadata->binding.pluginInstanceId, task->Metadata().binding.pluginInstanceId);
}

TEST_F(TaskDeliveryTest, DuplicatePreparationCannotCompleteOrDrainTheOriginalTask)
{
    auto original = Prepare();
    ASSERT_TRUE(original);
    const auto metadata = original->Metadata();
    const auto id = metadata.binding.taskId;
    ASSERT_TRUE(m_tasks.BeginDelivery(original));
    ASSERT_FALSE(Authorize(*original));
    const auto repeated = m_tasks.PrepareTask(metadata, 2, Deadline());
    ASSERT_TRUE(std::holds_alternative<TaskReport>(repeated));
    EXPECT_EQ(std::get<TaskReport>(repeated).Code(), ExecutionCode::kUnavailable);
    EXPECT_TRUE(std::get<TaskReport>(repeated).WasNotStarted());
    EXPECT_EQ(m_tasks.ActiveTaskCount(), 1U);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kAuthorized);
    const auto state = m_tasks.QueryExecutionState(id);
    if (!state) {
        FAIL() << "重复准备不能删除原任务状态";
        return;
    }
    EXPECT_EQ(state->phase, execution_contract::ExecutionPhase::kAccepted);
    EXPECT_FALSE(state->terminalCode);
    EXPECT_FALSE(state->stopReason);
    original->Complete(TaskReport::Failed(ExecutionCode::kTimeout, "通信结束但执行未退出", {}, {}, true));
    EXPECT_FALSE(m_tasks.BeginDelivery(original));
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);
}

TEST_F(TaskDeliveryTest, UnboundTaskRejectsWithoutLeavingAPreparedHalfState)
{
    auto invocation = test::TestInvocation("{}");
    const auto rejected = m_tasks.PrepareTask(invocation.assignment, invocation.input.ByteSize(), Deadline());
    ASSERT_TRUE(std::holds_alternative<TaskReport>(rejected));
    EXPECT_EQ(std::get<TaskReport>(rejected).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(std::get<TaskReport>(rejected).WasNotStarted());
    EXPECT_EQ(m_tasks.ActiveTaskCount(), 0U);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 0U);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().prepared, 0U);
}

TEST_F(TaskDeliveryTest, CancelledOrReplacedInstanceCannotBeginDelivery)
{
    auto cancelled = Prepare();
    ASSERT_TRUE(cancelled);
    ASSERT_TRUE(m_tasks.CancelExecution(cancelled->Metadata().binding.taskId, ExecutionCode::kCancelled));
    EXPECT_FALSE(m_tasks.BeginDelivery(cancelled));
    auto stale = Prepare();
    ASSERT_TRUE(stale);
    auto replacement = m_registration;
    replacement.instanceId = GenerateUuidV4();
    ASSERT_TRUE(m_plugins.CloseRegistration(
        {stale->Target().rpcEndpoint, stale->Target().instanceId, stale->Target().registrationSessionId}
    ));
    ASSERT_TRUE(dcp::test::RegisterPlugin(m_directory, test::EnabledRegistration(replacement)).IsSuccess());
    EXPECT_FALSE(m_tasks.BeginDelivery(stale));
}

TEST_F(TaskDeliveryTest, OldSessionTransportFailureDoesNotRemoveReregisteredProcess)
{
    auto oldTask = Prepare();
    ASSERT_TRUE(oldTask);
    const auto& old = oldTask->Target();
    ASSERT_TRUE(m_plugins.CloseRegistration({old.rpcEndpoint, old.instanceId, old.registrationSessionId}));
    const auto replacement = dcp::test::RegisterPlugin(m_directory, test::EnabledRegistration(m_registration));
    ASSERT_TRUE(replacement.IsSuccess()) << replacement.message;
    EXPECT_NE(replacement.instance.sessionId, old.registrationSessionId);
    const auto failure = oldTask->ClassifyFailure(
        TaskReport::Failed(ExecutionCode::kTransportFailure, "旧会话通信尾部迟到", {}, {}, true)
    );
    EXPECT_EQ(failure.Code(), ExecutionCode::kUnavailable);
    const auto current = m_directory.Find(old.instanceId);
    if (!current) {
        FAIL() << "重新登记后缺少当前插件实例快照";
    }
    EXPECT_EQ(current->registrationSessionId, replacement.instance.sessionId);
    EXPECT_EQ(current->activeInvocations, 1U);
}

TEST_F(TaskDeliveryTest, ConcurrentDeliveriesConsumeTheSameTaskOnlyOnce)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    std::promise<void> start;
    auto go = start.get_future().share();
    auto first = std::async(std::launch::async, [&] {
        go.wait();
        return m_tasks.BeginDelivery(task);
    });
    auto second = std::async(std::launch::async, [&] {
        go.wait();
        return m_tasks.BeginDelivery(task);
    });
    start.set_value();
    EXPECT_NE(first.get(), second.get());
    EXPECT_EQ(m_tasks.QueryDelivery(task->Metadata().binding.taskId, test::kTestInstanceId), Delivery::kReceiving);
}

TEST_F(TaskDeliveryTest, CancellationBeforeAuthorizationProvesNotStartedAndReleasesDeliveryOutsideLock)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    bool cancelled = false;
    ASSERT_TRUE(m_tasks.BeginDelivery(task, [&] {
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

TEST_F(TaskDeliveryTest, ResultAcknowledgmentIsIdempotentAndLateResultCannotReplaceCancellation)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.BeginDelivery(task));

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

TEST_F(TaskDeliveryTest, AuthorizeAndCancelRaceHaveOneConsistentWinner)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.BeginDelivery(task));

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

TEST_F(TaskDeliveryTest, AuthorizedDisconnectKeepsUnknownExecutionUntilExactDrainIsReported)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.BeginDelivery(task));
    {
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

TEST_F(TaskDeliveryTest, ConfirmedProcessExitReleasesOnlyTheMatchingTaskAfterTransport)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto taskId = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.BeginDelivery(task));
    ASSERT_FALSE(Authorize(*task));
    task->Complete(TaskReport::Failed(ExecutionCode::kTransportFailure, "插件进程退出", {}, {}, true));

    m_tasks.ConfirmPluginExit(GenerateUuidV4());
    ASSERT_TRUE(m_tasks.QueryExecutionState(taskId));
    EXPECT_EQ(m_tasks.QueryExecutionState(taskId)->phase, execution_contract::ExecutionPhase::kAccepted);
    m_tasks.ConfirmPluginExit(test::kTestInstanceId);
    ASSERT_TRUE(m_tasks.QueryExecutionState(taskId));
    EXPECT_EQ(m_tasks.QueryExecutionState(taskId)->phase, execution_contract::ExecutionPhase::kReturned);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);

    task.reset();
    m_owned.clear();
    EXPECT_TRUE(m_tasks.Stop());
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 0U);
}

TEST_F(TaskDeliveryTest, SyntheticCommunicationTimeoutCannotClaimCompleteResultDelivery)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.BeginDelivery(task));

    ASSERT_FALSE(Authorize(*task));
    const auto timeout = TaskReport::Failed(ExecutionCode::kTimeout, "本机通信期限已到", {}, {}, true);
    task->Complete(timeout);
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kCancelled);
    EXPECT_FALSE(m_tasks.ReportTaskResult(id, test::kTestInstanceId, timeout));
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().pendingConfirmations, 0U);
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().executionClaimed, 1U);
}

TEST_F(TaskDeliveryTest, ProcessExitClosesMissingConfirmationAfterCompleteResult)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.BeginDelivery(task));
    ASSERT_FALSE(Authorize(*task));
    auto result = Report(*task);
    task->RecordDelivery(result);
    task->Complete(result);
    m_tasks.ConfirmPluginExit(test::kTestInstanceId);
    EXPECT_EQ(m_tasks.QueryDelivery(id, test::kTestInstanceId), Delivery::kResultReceived);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);

    task.reset();
    m_owned.clear();
    EXPECT_TRUE(m_tasks.Stop());
    EXPECT_EQ(m_tasks.CaptureDeliverySnapshot().pendingConfirmations, 0U);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 0U);
}

TEST_F(TaskDeliveryTest, FinalResultConfirmationCollectsAlreadyDrainedAndAcknowledgedRecord)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.BeginDelivery(task));
    {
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

TEST_F(TaskDeliveryTest, AbandonedPreparedTaskReturnsPermitAndReservation)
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

TEST_F(TaskDeliveryTest, ReservationRejectsUnknownReleaseOrOperationWithoutPublishingTaskOrTakingCredit)
{
    auto invocation = test::TestInvocation("{}");
    const auto id = GenerateUuidV4();
    invocation.assignment.binding = {id, id, m_control, m_node, test::kTestInstanceId};
    const auto assignment = test::Assignment(invocation);
    for (const auto& invalidSelection :
         {PluginSelection{{assignment.selection.release.pluginId, "99.0.0"}, assignment.selection.operation},
          PluginSelection{assignment.selection.release, "unknown.operation"}}) {
        auto invalid = assignment;
        invalid.selection = invalidSelection;
        const auto prepared = m_tasks.PrepareTask(std::move(invalid), invocation.input.ByteSize(), Deadline());
        ASSERT_TRUE(std::holds_alternative<TaskReport>(prepared));
        const auto& failure = std::get<TaskReport>(prepared);
        EXPECT_EQ(failure.Code(), ExecutionCode::kNotFound);
        EXPECT_TRUE(failure.WasNotStarted());
        EXPECT_FALSE(m_tasks.QueryTask(id, test::kTestInstanceId));
        EXPECT_EQ(m_tasks.ActiveTaskCount(), 0U);
        EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 0U);
    }
    ASSERT_TRUE(Prepare());
}

TEST_F(TaskDeliveryTest, AdmissionRejectsBeforeInvalidOrOversizedInputCanConsumeAnotherReservation)
{
    for (std::size_t index = 0; index < m_tasks.MaxTaskCount(); ++index) {
        ASSERT_TRUE(Prepare());
    }
    execution_contract::ExecutionAssignment invalid;
    const auto prepared = m_tasks.PrepareTask(invalid, 1024 * 1024 * 1024, Deadline());
    ASSERT_TRUE(std::holds_alternative<TaskReport>(prepared));
    const auto& rejected = std::get<TaskReport>(prepared);
    EXPECT_EQ(rejected.Code(), ExecutionCode::kUnavailable);
    EXPECT_TRUE(rejected.WasNotStarted());
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), m_tasks.MaxTaskCount());
}

TEST_F(TaskDeliveryTest, ThrowingDeliveryCancellationStillKeepsOwnershipUntilTheLastTaskHandle)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.BeginDelivery(task, [] { throw std::runtime_error("模拟取消通知异常"); }));
    EXPECT_TRUE(m_tasks.CancelExecution(id, ExecutionCode::kCancelled));
    EXPECT_EQ(m_tasks.ActiveTaskCount(), 1U);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);
    task.reset();
    m_owned.clear();
    EXPECT_EQ(m_tasks.ActiveTaskCount(), 0U);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 0U);
}

TEST_F(TaskDeliveryTest, CompleteResultOwnershipSurvivesLossOfItsTransportAcknowledgement)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.BeginDelivery(task));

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

TEST_F(TaskDeliveryTest, LateResultAfterObservedCancellationCannotRevivePendingConfirmation)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.BeginDelivery(task));
    {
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

TEST_F(TaskDeliveryTest, ClassifiedFailureRequiresExactOriginalCodeAndLastConfirmationCollectsRealDrain)
{
    for (const auto code : {ExecutionCode::kInstanceMismatch, ExecutionCode::kTransportFailure}) {
        if (!m_directory.Contains(Token())) {
            ASSERT_TRUE(dcp::test::RegisterPlugin(m_directory, test::EnabledRegistration(m_registration)).IsSuccess());
        }
        auto task = Prepare();
        ASSERT_TRUE(task);
        const auto id = task->Metadata().binding.taskId;
        ASSERT_TRUE(m_tasks.BeginDelivery(task));
        {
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

TEST_F(TaskDeliveryTest, FailureCodeWithoutRecordedClassificationCannotConfirmDifferentDeliveredCode)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.BeginDelivery(task));
    {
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

TEST_F(TaskDeliveryTest, ClassifiedFailureConfirmationCannotReviveCancelledBusinessOutcome)
{
    auto task = Prepare();
    ASSERT_TRUE(task);
    const auto id = task->Metadata().binding.taskId;
    ASSERT_TRUE(m_tasks.BeginDelivery(task));
    {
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

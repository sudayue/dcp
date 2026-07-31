#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Task/TaskCoordinator.h"

namespace dcp {
namespace {

template <typename TPredicate>
bool WaitUntil(TPredicate predicate, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return predicate();
}

PluginExecutionTarget MakeTarget(const std::string& instanceId)
{
    return {"model/7", instanceId, "127.0.0.1:9001"};
}

TaskStartCommand MakeStartCommand(const std::string& jobId)
{
    return {jobId, "model/7", "{}"};
}

TEST(TaskCoordinatorTest, DuplicateStartKeepsOriginalInstanceAndStartsOnlyOnce)
{
    std::atomic<int> selectionCount{0};
    std::atomic<int> startCount{0};
    TaskCoordinatorOptions options;
    options.pollInterval = std::chrono::milliseconds(5);
    TaskCapacity capacity(4);
    TaskCoordinator coordinator(
        options, capacity,
        [&](const std::string&) {
            const int selection = selectionCount.fetch_add(1);
            return std::optional<PluginExecutionTarget>(MakeTarget(selection == 0 ? "instance-a" : "instance-b"));
        },
        [&](const PluginExecutionTarget&, const std::string&, const std::string&) {
            startCount.fetch_add(1);
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) {
            ExecutionQueryResult result;
            result.status = ExecutionQueryStatus::kFound;
            result.state = TaskExecutionState::kRunning;
            return result;
        });

    const TaskStartResult firstResult = coordinator.StartTask(MakeStartCommand("job-1"));
    const TaskStartResult duplicateResult = coordinator.StartTask(MakeStartCommand("job-1"));

    EXPECT_EQ(ResultCode::kOk, firstResult.status.code);
    EXPECT_EQ(ResultCode::kOk, duplicateResult.status.code);
    EXPECT_EQ(1, selectionCount.load());
    EXPECT_EQ(1, startCount.load());
    const auto binding = coordinator.FindBinding("job-1");
    ASSERT_TRUE(binding.has_value());
    EXPECT_EQ("instance-a", binding->instanceId);
}

TEST(TaskCoordinatorTest, UncertainStartQueriesOnlyBoundInstance)
{
    std::mutex queryMutex;
    std::vector<std::string> queriedInstances;
    TaskCoordinatorOptions options;
    options.pollInterval = std::chrono::milliseconds(5);
    TaskCapacity capacity(4);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kUncertain, "响应不确定"};
        },
        [&](const PluginExecutionTarget& target, const std::string&) {
            std::lock_guard<std::mutex> lock(queryMutex);
            queriedInstances.push_back(target.instanceId);
            ExecutionQueryResult result;
            result.status = ExecutionQueryStatus::kFound;
            result.state = TaskExecutionState::kRunning;
            return result;
        });
    coordinator.Start();

    const TaskStartResult result = coordinator.StartTask(MakeStartCommand("job-uncertain"));
    ASSERT_EQ(ResultCode::kOk, result.status.code);
    ASSERT_TRUE(WaitUntil(
        [&]() {
            std::lock_guard<std::mutex> lock(queryMutex);
            return !queriedInstances.empty();
        },
        std::chrono::milliseconds(200)));
    coordinator.Stop();
    std::lock_guard<std::mutex> lock(queryMutex);
    EXPECT_TRUE(std::all_of(queriedInstances.begin(), queriedInstances.end(),
                            [](const std::string& instanceId) { return instanceId == "instance-a"; }));
}

TEST(TaskCoordinatorTest, StateEventsUseMonotonicRevisionAndTerminalStateIsStable)
{
    std::atomic<int> queryCount{0};
    std::mutex eventMutex;
    std::vector<WorkerTaskEvent> events;
    TaskCoordinatorOptions options;
    options.pollInterval = std::chrono::milliseconds(5);
    TaskCapacity capacity(4);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [&](const PluginExecutionTarget&, const std::string&) {
            ExecutionQueryResult result;
            result.status = ExecutionQueryStatus::kFound;
            const int currentQuery = queryCount.fetch_add(1);
            result.state = currentQuery == 0 ? TaskExecutionState::kRunning : TaskExecutionState::kSucceeded;
            result.progressPercent = currentQuery == 0 ? 0 : 100;
            result.result = R"({"value":"done"})";
            return result;
        });
    coordinator.SetEventCallback([&](const WorkerTaskEvent& event) {
        std::lock_guard<std::mutex> lock(eventMutex);
        events.push_back(event);
    });
    coordinator.Start();

    const TaskStartResult result = coordinator.StartTask(MakeStartCommand("job-events"));
    EXPECT_EQ(ResultCode::kOk, result.status.code);
    ASSERT_TRUE(WaitUntil([&]() { return capacity.Capture().activeTasks == 0; }, std::chrono::milliseconds(200)));
    coordinator.Stop();

    std::lock_guard<std::mutex> lock(eventMutex);
    ASSERT_EQ(2U, events.size());
    EXPECT_EQ(TaskExecutionState::kRunning, events[0].state);
    EXPECT_EQ(TaskExecutionState::kSucceeded, events[1].state);
    EXPECT_EQ(1U, events[0].eventRevision);
    EXPECT_EQ(2U, events[1].eventRevision);
}

TEST(TaskCoordinatorTest, FailingBoundInstanceFailsOnlyItsActiveTasks)
{
    TaskCapacity capacity(4);
    TaskCoordinator coordinator(
        {}, capacity, [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) { return ExecutionQueryResult{}; });
    const TaskStartResult startResult = coordinator.StartTask(MakeStartCommand("job-expired"));
    EXPECT_EQ(ResultCode::kOk, startResult.status.code);

    coordinator.FailBindingsForInstance("instance-a", "插件租约已过期");

    const TaskQueryResult getResult = coordinator.GetTask({"job-expired"});
    EXPECT_EQ(TaskExecutionState::kFailed, getResult.state);
    EXPECT_EQ("插件租约已过期", getResult.errorMessage);
    EXPECT_EQ(0U, capacity.Capture().activeTasks);
}

TEST(TaskCoordinatorTest, PollDoesNotQueryWhileStartDispatchIsInFlight)
{
    std::mutex dispatchMutex;
    std::condition_variable dispatchCondition;
    bool dispatchEntered = false;
    bool allowDispatchToReturn = false;
    std::atomic<int> queryCount{0};
    TaskCapacity capacity(4);
    TaskCoordinator coordinator(
        {}, capacity, [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [&](const PluginExecutionTarget&, const std::string&, const std::string&) {
            std::unique_lock<std::mutex> lock(dispatchMutex);
            dispatchEntered = true;
            dispatchCondition.notify_all();
            dispatchCondition.wait(lock, [&]() { return allowDispatchToReturn; });
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [&](const PluginExecutionTarget&, const std::string&) {
            queryCount.fetch_add(1);
            return ExecutionQueryResult{};
        });

    std::thread startThread([&]() { coordinator.StartTask(MakeStartCommand("job-dispatching")); });

    {
        std::unique_lock<std::mutex> lock(dispatchMutex);
        dispatchCondition.wait(lock, [&]() { return dispatchEntered; });
    }
    coordinator.PollOnce();
    EXPECT_EQ(0, queryCount.load());

    {
        std::lock_guard<std::mutex> lock(dispatchMutex);
        allowDispatchToReturn = true;
    }
    dispatchCondition.notify_all();
    startThread.join();
}

TEST(TaskCoordinatorTest, AcceptedDispatchCannotOverrideConcurrentInstanceFailure)
{
    std::mutex dispatchMutex;
    std::condition_variable dispatchCondition;
    bool dispatchEntered = false;
    bool allowDispatchToReturn = false;
    TaskCapacity capacity(4);
    TaskCoordinator coordinator(
        {}, capacity, [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [&](const PluginExecutionTarget&, const std::string&, const std::string&) {
            std::unique_lock<std::mutex> lock(dispatchMutex);
            dispatchEntered = true;
            dispatchCondition.notify_all();
            dispatchCondition.wait(lock, [&]() { return allowDispatchToReturn; });
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) { return ExecutionQueryResult{}; });

    TaskStartResult startResult;
    std::thread startThread([&]() { startResult = coordinator.StartTask(MakeStartCommand("job-invalidated-during-dispatch")); });

    {
        std::unique_lock<std::mutex> lock(dispatchMutex);
        dispatchCondition.wait(lock, [&]() { return dispatchEntered; });
    }
    coordinator.FailBindingsForInstance("instance-a", "插件实例已失效");
    {
        std::lock_guard<std::mutex> lock(dispatchMutex);
        allowDispatchToReturn = true;
    }
    dispatchCondition.notify_all();
    startThread.join();

    EXPECT_EQ(ResultCode::kUnavailable, startResult.status.code);
    EXPECT_EQ(WorkerExecutionFailureReason::kRejected, startResult.failureReason);
    const auto binding = coordinator.FindBinding("job-invalidated-during-dispatch");
    ASSERT_TRUE(binding.has_value());
    EXPECT_EQ(TaskBindingPhase::kTerminal, binding->phase);
    EXPECT_EQ(TaskExecutionState::kFailed, binding->state);
}

TEST(TaskCoordinatorTest, InvalidPluginStateAndProgressCannotCorruptBinding)
{
    std::atomic<int> queryCount{0};
    TaskCoordinatorOptions options;
    options.queryFailureThreshold = 10;
    TaskCapacity capacity(4);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [&](const PluginExecutionTarget&, const std::string&) {
            ExecutionQueryResult result;
            result.status = ExecutionQueryStatus::kFound;
            const int currentQuery = queryCount.fetch_add(1);
            result.state =
                currentQuery == 1 ? TaskExecutionState::kPending : TaskExecutionState::kRunning;
            result.progressPercent = currentQuery == 0 ? 50 : (currentQuery == 1 ? 60 : 101);
            return result;
        });

    const TaskStartResult startResult = coordinator.StartTask(MakeStartCommand("job-invalid-state"));
    ASSERT_EQ(WorkerExecutionFailureReason::kNone, startResult.failureReason);

    coordinator.PollOnce();
    coordinator.PollOnce();
    coordinator.PollOnce();

    const auto binding = coordinator.FindBinding("job-invalid-state");
    ASSERT_TRUE(binding.has_value());
    EXPECT_EQ(TaskBindingPhase::kQuerying, binding->phase);
    EXPECT_EQ(TaskExecutionState::kRunning, binding->state);
    EXPECT_EQ(50U, binding->progressPercent);
}

TEST(TaskCoordinatorTest, TaskPollingNeverExceedsConfiguredConcurrencyOrCycleBudget)
{
    std::mutex queryMutex;
    std::condition_variable queryCondition;
    bool releaseQueries = false;
    std::atomic<int> currentQueries{0};
    std::atomic<int> maximumQueries{0};
    std::atomic<int> totalQueries{0};
    TaskCoordinatorOptions options;
    options.maxConcurrentPolls = 3;
    options.maxPollsPerCycle = 5;
    TaskCapacity capacity(8);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [&](const PluginExecutionTarget&, const std::string&) {
            const int concurrentQueries = currentQueries.fetch_add(1) + 1;
            int observedMaximum = maximumQueries.load();
            while (observedMaximum < concurrentQueries &&
                   !maximumQueries.compare_exchange_weak(observedMaximum, concurrentQueries)) {
            }
            totalQueries.fetch_add(1);
            {
                std::unique_lock<std::mutex> lock(queryMutex);
                queryCondition.wait(lock, [&]() { return releaseQueries; });
            }
            currentQueries.fetch_sub(1);
            ExecutionQueryResult result;
            result.status = ExecutionQueryStatus::kFound;
            result.state = TaskExecutionState::kRunning;
            return result;
        });

    for (int index = 0; index < 8; ++index) {
        const TaskStartResult result = coordinator.StartTask(MakeStartCommand("job-poll-budget-" + std::to_string(index)));
        ASSERT_EQ(WorkerExecutionFailureReason::kNone, result.failureReason);
    }

    std::thread pollThread([&]() { coordinator.PollOnce(); });
    ASSERT_TRUE(WaitUntil([&]() { return currentQueries.load() == 3; }, std::chrono::milliseconds(200)));
    {
        std::lock_guard<std::mutex> lock(queryMutex);
        releaseQueries = true;
    }
    queryCondition.notify_all();
    pollThread.join();

    EXPECT_EQ(3, maximumQueries.load());
    EXPECT_EQ(5, totalQueries.load());
}

TEST(TaskCoordinatorTest, StopWaitsOnlyForBoundedInFlightRpc)
{
    std::mutex queryMutex;
    std::condition_variable queryCondition;
    bool releaseQueries = false;
    std::atomic<int> currentQueries{0};
    std::atomic<int> totalQueries{0};
    TaskCoordinatorOptions options;
    options.pollInterval = std::chrono::milliseconds(1);
    options.maxConcurrentPolls = 2;
    options.maxPollsPerCycle = 20;
    TaskCapacity capacity(6);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [&](const PluginExecutionTarget&, const std::string&) {
            currentQueries.fetch_add(1);
            totalQueries.fetch_add(1);
            std::unique_lock<std::mutex> lock(queryMutex);
            queryCondition.wait(lock, [&]() { return releaseQueries; });
            currentQueries.fetch_sub(1);
            return ExecutionQueryResult{};
        });
    for (int index = 0; index < 6; ++index) {
        const TaskStartResult result = coordinator.StartTask(MakeStartCommand("job-stop-window-" + std::to_string(index)));
        ASSERT_EQ(WorkerExecutionFailureReason::kNone, result.failureReason);
    }
    ASSERT_TRUE(coordinator.Start());
    ASSERT_TRUE(WaitUntil([&]() { return currentQueries.load() == 2; }, std::chrono::milliseconds(200)));

    std::thread stopThread([&]() { coordinator.Stop(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    {
        std::lock_guard<std::mutex> lock(queryMutex);
        releaseQueries = true;
    }
    queryCondition.notify_all();
    stopThread.join();

    EXPECT_EQ(2, totalQueries.load());
    EXPECT_EQ(0U, capacity.Capture().activeTasks);
}

TEST(TaskCoordinatorTest, CapacityExhaustionReturnsTypedReason)
{
    TaskCoordinatorOptions options;
    TaskCapacity capacity(1);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) { return ExecutionQueryResult{}; });

    const TaskStartResult firstResult = coordinator.StartTask(MakeStartCommand("job-capacity-1"));
    ASSERT_EQ(WorkerExecutionFailureReason::kNone, firstResult.failureReason);
    const TaskStartResult secondResult = coordinator.StartTask(MakeStartCommand("job-capacity-2"));
    EXPECT_EQ(WorkerExecutionFailureReason::kCapacityExhausted, secondResult.failureReason);
    EXPECT_EQ(ResultCode::kUnavailable, secondResult.status.code);
}

TEST(TaskCoordinatorTest, RejectedStartReleasesPermitExactlyOnce)
{
    TaskCapacity capacity(1);
    TaskCoordinator coordinator(
        {}, capacity, [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kRejected, "插件拒绝"};
        },
        [](const PluginExecutionTarget&, const std::string&) { return ExecutionQueryResult{}; });

    const TaskStartResult result = coordinator.StartTask(MakeStartCommand("job-rejected"));
    EXPECT_EQ(WorkerExecutionFailureReason::kRejected, result.failureReason);
    EXPECT_EQ(0U, capacity.Capture().activeTasks);
    EXPECT_EQ(2U, capacity.Capture().sourceGeneration);
}

TEST(TaskCoordinatorTest, DuplicateJobDoesNotRetainSecondPermit)
{
    TaskCapacity capacity(2);
    TaskCoordinator coordinator(
        {}, capacity, [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) { return ExecutionQueryResult{}; });

    const TaskStartResult firstResult = coordinator.StartTask(MakeStartCommand("job-duplicate-permit"));
    ASSERT_EQ(WorkerExecutionFailureReason::kNone, firstResult.failureReason);
    const TaskStartResult duplicateResult = coordinator.StartTask(MakeStartCommand("job-duplicate-permit"));
    ASSERT_EQ(WorkerExecutionFailureReason::kNone, duplicateResult.failureReason);
    EXPECT_EQ(1U, capacity.Capture().activeTasks);
}

TEST(TaskCoordinatorTest, StopReleasesAllActivePermits)
{
    TaskCapacity capacity(2);
    TaskCoordinator coordinator(
        {}, capacity, [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) { return ExecutionQueryResult{}; });
    for (int index = 0; index < 2; ++index) {
        const TaskStartResult result = coordinator.StartTask(MakeStartCommand("job-stop-" + std::to_string(index)));
        ASSERT_EQ(WorkerExecutionFailureReason::kNone, result.failureReason);
    }

    coordinator.Stop();

    EXPECT_EQ(0U, capacity.Capture().activeTasks);
}

TEST(TaskCoordinatorTest, TerminalTaskExpiresAfterRetention)
{
    auto currentTime = std::chrono::steady_clock::time_point{};
    TaskCoordinatorOptions options;
    options.terminalRetention = std::chrono::milliseconds(10);
    options.clockNow = [&currentTime]() { return currentTime; };
    TaskCapacity capacity(1);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) {
            ExecutionQueryResult result;
            result.status = ExecutionQueryStatus::kFound;
            result.state = TaskExecutionState::kSucceeded;
            result.progressPercent = 100;
            return result;
        });
    const TaskStartResult startResult = coordinator.StartTask(MakeStartCommand("job-retention"));
    ASSERT_EQ(WorkerExecutionFailureReason::kNone, startResult.failureReason);
    coordinator.PollOnce();

    const TaskQueryResult retainedResult = coordinator.GetTask({"job-retention"});
    ASSERT_EQ(ResultCode::kOk, retainedResult.status.code);

    currentTime += std::chrono::milliseconds(11);
    const TaskQueryResult expiredResult = coordinator.GetTask({"job-retention"});
    EXPECT_EQ(ResultCode::kNotFound, expiredResult.status.code);
}

TEST(TaskCoordinatorTest, TerminalTaskCountRemainsBounded)
{
    TaskCoordinatorOptions options;
    options.maxTerminalTasks = 2;
    TaskCapacity capacity(1);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) {
            ExecutionQueryResult result;
            result.status = ExecutionQueryStatus::kFound;
            result.state = TaskExecutionState::kSucceeded;
            result.progressPercent = 100;
            return result;
        });
    for (int index = 0; index < 3; ++index) {
        const TaskStartResult result = coordinator.StartTask(MakeStartCommand("job-terminal-" + std::to_string(index)));
        ASSERT_EQ(WorkerExecutionFailureReason::kNone, result.failureReason);
        coordinator.PollOnce();
    }

    int retainedTasks = 0;
    for (int index = 0; index < 3; ++index) {
        const TaskQueryResult result = coordinator.GetTask({"job-terminal-" + std::to_string(index)});
        retainedTasks += result.status.code == ResultCode::kOk ? 1 : 0;
    }
    EXPECT_EQ(2, retainedTasks);
}

TEST(TaskCoordinatorTest, TerminalResultByteBudgetEvictsOldestRecord)
{
    TaskCoordinatorOptions options;
    options.maxTotalResultBytes = 1;
    TaskCapacity capacity(1);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) {
            ExecutionQueryResult result;
            result.status = ExecutionQueryStatus::kFound;
            result.state = TaskExecutionState::kSucceeded;
            result.progressPercent = 100;
            result.result = R"({"value":"retained-result"})";
            return result;
        });
    const TaskStartResult startResult = coordinator.StartTask(MakeStartCommand("job-byte-budget"));
    ASSERT_EQ(WorkerExecutionFailureReason::kNone, startResult.failureReason);
    coordinator.PollOnce();

    const TaskQueryResult getResult = coordinator.GetTask({"job-byte-budget"});
    EXPECT_EQ(ResultCode::kNotFound, getResult.status.code);
}

TEST(TaskCoordinatorTest, ActiveTaskIsNeverEvictedByTerminalBudgets)
{
    TaskCoordinatorOptions options;
    options.maxTerminalTasks = 0;
    options.maxTotalResultBytes = 0;
    TaskCapacity capacity(1);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) { return ExecutionQueryResult{}; });
    const TaskStartResult startResult = coordinator.StartTask(MakeStartCommand("job-active-budget"));
    ASSERT_EQ(WorkerExecutionFailureReason::kNone, startResult.failureReason);

    const TaskQueryResult getResult = coordinator.GetTask({"job-active-budget"});
    EXPECT_EQ(ResultCode::kOk, getResult.status.code);
    EXPECT_EQ(1U, capacity.Capture().activeTasks);
}

TEST(TaskCoordinatorTest, OversizedResultFailsWithoutRetainingResult)
{
    TaskCoordinatorOptions options;
    options.maxResultBytesPerTask = 8;
    TaskCapacity capacity(1);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) {
            ExecutionQueryResult result;
            result.status = ExecutionQueryStatus::kFound;
            result.state = TaskExecutionState::kSucceeded;
            result.progressPercent = 100;
            result.result.assign(64, 'x');
            return result;
        });
    const TaskStartResult startResult = coordinator.StartTask(MakeStartCommand("job-oversized-result"));
    ASSERT_EQ(WorkerExecutionFailureReason::kNone, startResult.failureReason);
    coordinator.PollOnce();

    const TaskQueryResult getResult = coordinator.GetTask({"job-oversized-result"});

    EXPECT_EQ(TaskExecutionState::kFailed, getResult.state);
    EXPECT_EQ("任务结果超过 Worker 保留上限", getResult.errorMessage);
    EXPECT_TRUE(getResult.resultJson.empty());
    EXPECT_EQ(0U, capacity.Capture().activeTasks);
}

TEST(TaskCoordinatorTest, SameJobConcurrentRequestsShareSingleReservation)
{
    std::mutex selectMutex;
    std::condition_variable selectCondition;
    bool selectEntered = false;
    bool releaseSelect = false;
    std::atomic<int> selectCount{0};
    std::atomic<int> startCount{0};
    TaskCoordinatorOptions options;
    options.pollInterval = std::chrono::milliseconds(5);
    TaskCapacity capacity(1);  // maxTasks=1：旧实现下并发同 job 会返回 CapacityExhausted
    TaskCoordinator coordinator(
        options, capacity,
        [&](const std::string&) {
            // owner 在此阻塞，确保另一同 job 请求到达时 reservation 已存在并等待
            selectCount.fetch_add(1);
            std::unique_lock<std::mutex> lock(selectMutex);
            selectEntered = true;
            selectCondition.notify_all();
            selectCondition.wait(lock, [&]() { return releaseSelect; });
            return std::optional<PluginExecutionTarget>(MakeTarget("instance-a"));
        },
        [&](const PluginExecutionTarget&, const std::string&, const std::string&) {
            startCount.fetch_add(1);
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) {
            ExecutionQueryResult result;
            result.status = ExecutionQueryStatus::kFound;
            result.state = TaskExecutionState::kSucceeded;
            result.progressPercent = 100;
            return result;
        });

    std::mutex barrierMutex;
    std::condition_variable barrierCondition;
    int arrivals = 0;
    auto awaitBarrier = [&]() {
        std::unique_lock<std::mutex> lock(barrierMutex);
        if (++arrivals == 2) {
            barrierCondition.notify_all();
        } else {
            barrierCondition.wait(lock, [&]() { return arrivals == 2; });
        }
    };

    TaskStartResult resultA;
    TaskStartResult resultB;
    std::thread threadA([&]() {
        awaitBarrier();
        resultA = coordinator.StartTask(MakeStartCommand("job-single-flight"));
    });
    std::thread threadB([&]() {
        awaitBarrier();
        resultB = coordinator.StartTask(MakeStartCommand("job-single-flight"));
    });

    {
        std::unique_lock<std::mutex> lock(selectMutex);
        selectCondition.wait(lock, [&]() { return selectEntered; });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    {
        std::lock_guard<std::mutex> lock(selectMutex);
        releaseSelect = true;
    }
    selectCondition.notify_all();
    threadA.join();
    threadB.join();

    // 只有一个请求成为 reservation owner 调用 Plugin Start；另一个等待并返回同一幂等结果
    EXPECT_EQ(1, selectCount.load());
    EXPECT_EQ(1, startCount.load());
    EXPECT_EQ(ResultCode::kOk, resultA.status.code);
    EXPECT_EQ(ResultCode::kOk, resultB.status.code);
    EXPECT_NE(WorkerExecutionFailureReason::kCapacityExhausted, resultA.failureReason);
    EXPECT_NE(WorkerExecutionFailureReason::kCapacityExhausted, resultB.failureReason);
    EXPECT_EQ(1U, capacity.Capture().activeTasks);

    // 任务终态后 permit 归零
    coordinator.PollOnce();
    EXPECT_TRUE(WaitUntil([&]() { return capacity.Capture().activeTasks == 0; }, std::chrono::milliseconds(200)));
}

}  // namespace
}  // namespace dcp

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

TEST(TaskCoordinatorTest, DuplicateStartKeepsOriginalInstanceAndStartsOnlyOnce)
{
    std::atomic<int> selectionCount{0};
    std::atomic<int> startCount{0};
    TaskCoordinatorOptions options;
    options.pollInterval = std::chrono::milliseconds(5);
    ExecutionCapacity capacity(4);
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
            result.state = dcp::plugin::v1::EXECUTION_STATE_RUNNING;
            return result;
        });

    dcp::v1::StartTaskRequest request;
    request.set_job_id("job-1");
    request.set_route_key("model/7");
    request.set_payload_json("{}");
    dcp::v1::StartTaskResponse firstResponse;
    dcp::v1::StartTaskResponse duplicateResponse;

    coordinator.StartTask(request, &firstResponse);
    coordinator.StartTask(request, &duplicateResponse);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, firstResponse.status().code());
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, duplicateResponse.status().code());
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
    ExecutionCapacity capacity(4);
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
            result.state = dcp::plugin::v1::EXECUTION_STATE_RUNNING;
            return result;
        });
    coordinator.Start();

    dcp::v1::StartTaskRequest request;
    request.set_job_id("job-uncertain");
    request.set_route_key("model/7");
    request.set_payload_json("{}");
    dcp::v1::StartTaskResponse response;
    coordinator.StartTask(request, &response);

    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, response.status().code());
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
    ExecutionCapacity capacity(4);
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
            result.state = currentQuery == 0 ? dcp::plugin::v1::EXECUTION_STATE_RUNNING
                                             : dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED;
            result.progressPercent = currentQuery == 0 ? 0 : 100;
            (*result.result.mutable_fields())["value"].set_string_value("done");
            return result;
        });
    coordinator.SetEventCallback([&](const WorkerTaskEvent& event) {
        std::lock_guard<std::mutex> lock(eventMutex);
        events.push_back(event);
    });
    coordinator.Start();

    dcp::v1::StartTaskRequest request;
    request.set_job_id("job-events");
    request.set_route_key("model/7");
    request.set_payload_json("{}");
    dcp::v1::StartTaskResponse response;
    coordinator.StartTask(request, &response);
    ASSERT_TRUE(WaitUntil([&]() { return capacity.Capture().activeTasks == 0; }, std::chrono::milliseconds(200)));
    coordinator.Stop();

    std::lock_guard<std::mutex> lock(eventMutex);
    ASSERT_EQ(2U, events.size());
    EXPECT_EQ(dcp::v1::JOB_STATE_RUNNING, events[0].state);
    EXPECT_EQ(dcp::v1::JOB_STATE_SUCCEEDED, events[1].state);
    EXPECT_EQ(1U, events[0].eventRevision);
    EXPECT_EQ(2U, events[1].eventRevision);
}

TEST(TaskCoordinatorTest, FailingBoundInstanceFailsOnlyItsActiveTasks)
{
    ExecutionCapacity capacity(4);
    TaskCoordinator coordinator(
        {}, capacity, [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) { return ExecutionQueryResult{}; });
    dcp::v1::StartTaskRequest request;
    request.set_job_id("job-expired");
    request.set_route_key("model/7");
    request.set_payload_json("{}");
    dcp::v1::StartTaskResponse response;
    coordinator.StartTask(request, &response);

    coordinator.FailBindingsForInstance("instance-a", "插件租约已过期");

    dcp::v1::GetTaskRequest getRequest;
    getRequest.set_job_id("job-expired");
    dcp::v1::GetTaskResponse getResponse;
    coordinator.GetTask(getRequest, &getResponse);
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, getResponse.state());
    EXPECT_EQ("插件租约已过期", getResponse.error_message());
    EXPECT_EQ(0U, capacity.Capture().activeTasks);
}

TEST(TaskCoordinatorTest, PollDoesNotQueryWhileStartDispatchIsInFlight)
{
    std::mutex dispatchMutex;
    std::condition_variable dispatchCondition;
    bool dispatchEntered = false;
    bool allowDispatchToReturn = false;
    std::atomic<int> queryCount{0};
    ExecutionCapacity capacity(4);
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

    dcp::v1::StartTaskRequest request;
    request.set_job_id("job-dispatching");
    request.set_route_key("model/7");
    request.set_payload_json("{}");
    dcp::v1::StartTaskResponse response;
    std::thread startThread([&]() { coordinator.StartTask(request, &response); });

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
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, response.status().code());
}

TEST(TaskCoordinatorTest, AcceptedDispatchCannotOverrideConcurrentInstanceFailure)
{
    std::mutex dispatchMutex;
    std::condition_variable dispatchCondition;
    bool dispatchEntered = false;
    bool allowDispatchToReturn = false;
    ExecutionCapacity capacity(4);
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

    dcp::v1::StartTaskRequest request;
    request.set_job_id("job-invalidated-during-dispatch");
    request.set_route_key("model/7");
    request.set_payload_json("{}");
    dcp::v1::StartTaskResponse response;
    WorkerExecutionFailureReason failureReason = WorkerExecutionFailureReason::kNone;
    std::thread startThread([&]() { failureReason = coordinator.StartTask(request, &response); });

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

    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, response.status().code());
    EXPECT_EQ(WorkerExecutionFailureReason::kRejected, failureReason);
    const auto binding = coordinator.FindBinding(request.job_id());
    ASSERT_TRUE(binding.has_value());
    EXPECT_EQ(TaskBindingPhase::kTerminal, binding->phase);
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, binding->state);
}

TEST(TaskCoordinatorTest, InvalidPluginStateAndProgressCannotCorruptBinding)
{
    std::atomic<int> queryCount{0};
    TaskCoordinatorOptions options;
    options.queryFailureThreshold = 10;
    ExecutionCapacity capacity(4);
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
                currentQuery == 1 ? dcp::plugin::v1::EXECUTION_STATE_PENDING : dcp::plugin::v1::EXECUTION_STATE_RUNNING;
            result.progressPercent = currentQuery == 0 ? 50 : (currentQuery == 1 ? 60 : 101);
            return result;
        });

    dcp::v1::StartTaskRequest request;
    request.set_job_id("job-invalid-state");
    request.set_route_key("model/7");
    request.set_payload_json("{}");
    dcp::v1::StartTaskResponse response;
    ASSERT_EQ(WorkerExecutionFailureReason::kNone, coordinator.StartTask(request, &response));

    coordinator.PollOnce();
    coordinator.PollOnce();
    coordinator.PollOnce();

    const auto binding = coordinator.FindBinding(request.job_id());
    ASSERT_TRUE(binding.has_value());
    EXPECT_EQ(TaskBindingPhase::kQuerying, binding->phase);
    EXPECT_EQ(dcp::v1::JOB_STATE_RUNNING, binding->state);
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
    ExecutionCapacity capacity(8);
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
            result.state = dcp::plugin::v1::EXECUTION_STATE_RUNNING;
            return result;
        });

    for (int index = 0; index < 8; ++index) {
        dcp::v1::StartTaskRequest request;
        request.set_job_id("job-poll-budget-" + std::to_string(index));
        request.set_route_key("model/7");
        request.set_payload_json("{}");
        dcp::v1::StartTaskResponse response;
        ASSERT_EQ(WorkerExecutionFailureReason::kNone, coordinator.StartTask(request, &response));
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
    ExecutionCapacity capacity(6);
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
        dcp::v1::StartTaskRequest request;
        request.set_job_id("job-stop-window-" + std::to_string(index));
        request.set_route_key("model/7");
        request.set_payload_json("{}");
        dcp::v1::StartTaskResponse response;
        ASSERT_EQ(WorkerExecutionFailureReason::kNone, coordinator.StartTask(request, &response));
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
    ExecutionCapacity capacity(1);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) { return ExecutionQueryResult{}; });
    dcp::v1::StartTaskRequest firstRequest;
    firstRequest.set_job_id("job-capacity-1");
    firstRequest.set_route_key("model/7");
    firstRequest.set_payload_json("{}");
    dcp::v1::StartTaskRequest secondRequest = firstRequest;
    secondRequest.set_job_id("job-capacity-2");
    dcp::v1::StartTaskResponse firstResponse;
    dcp::v1::StartTaskResponse secondResponse;

    ASSERT_EQ(WorkerExecutionFailureReason::kNone, coordinator.StartTask(firstRequest, &firstResponse));
    EXPECT_EQ(WorkerExecutionFailureReason::kCapacityExhausted, coordinator.StartTask(secondRequest, &secondResponse));
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, secondResponse.status().code());
}

TEST(TaskCoordinatorTest, RejectedStartReleasesPermitExactlyOnce)
{
    ExecutionCapacity capacity(1);
    TaskCoordinator coordinator(
        {}, capacity, [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kRejected, "插件拒绝"};
        },
        [](const PluginExecutionTarget&, const std::string&) { return ExecutionQueryResult{}; });
    dcp::v1::StartTaskRequest request;
    request.set_job_id("job-rejected");
    request.set_route_key("model/7");
    request.set_payload_json("{}");
    dcp::v1::StartTaskResponse response;

    EXPECT_EQ(WorkerExecutionFailureReason::kRejected, coordinator.StartTask(request, &response));
    EXPECT_EQ(0U, capacity.Capture().activeTasks);
    EXPECT_EQ(2U, capacity.Capture().sourceGeneration);
}

TEST(TaskCoordinatorTest, DuplicateJobDoesNotRetainSecondPermit)
{
    ExecutionCapacity capacity(2);
    TaskCoordinator coordinator(
        {}, capacity, [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) { return ExecutionQueryResult{}; });
    dcp::v1::StartTaskRequest request;
    request.set_job_id("job-duplicate-permit");
    request.set_route_key("model/7");
    request.set_payload_json("{}");
    dcp::v1::StartTaskResponse firstResponse;
    dcp::v1::StartTaskResponse duplicateResponse;

    ASSERT_EQ(WorkerExecutionFailureReason::kNone, coordinator.StartTask(request, &firstResponse));
    ASSERT_EQ(WorkerExecutionFailureReason::kNone, coordinator.StartTask(request, &duplicateResponse));
    EXPECT_EQ(1U, capacity.Capture().activeTasks);
}

TEST(TaskCoordinatorTest, StopReleasesAllActivePermits)
{
    ExecutionCapacity capacity(2);
    TaskCoordinator coordinator(
        {}, capacity, [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) { return ExecutionQueryResult{}; });
    for (int index = 0; index < 2; ++index) {
        dcp::v1::StartTaskRequest request;
        request.set_job_id("job-stop-" + std::to_string(index));
        request.set_route_key("model/7");
        request.set_payload_json("{}");
        dcp::v1::StartTaskResponse response;
        ASSERT_EQ(WorkerExecutionFailureReason::kNone, coordinator.StartTask(request, &response));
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
    ExecutionCapacity capacity(1);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) {
            ExecutionQueryResult result;
            result.status = ExecutionQueryStatus::kFound;
            result.state = dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED;
            result.progressPercent = 100;
            return result;
        });
    dcp::v1::StartTaskRequest startRequest;
    startRequest.set_job_id("job-retention");
    startRequest.set_route_key("model/7");
    startRequest.set_payload_json("{}");
    dcp::v1::StartTaskResponse startResponse;
    ASSERT_EQ(WorkerExecutionFailureReason::kNone, coordinator.StartTask(startRequest, &startResponse));
    coordinator.PollOnce();

    dcp::v1::GetTaskRequest getRequest;
    getRequest.set_job_id(startRequest.job_id());
    dcp::v1::GetTaskResponse retainedResponse;
    coordinator.GetTask(getRequest, &retainedResponse);
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, retainedResponse.status().code());

    currentTime += std::chrono::milliseconds(11);
    dcp::v1::GetTaskResponse expiredResponse;
    coordinator.GetTask(getRequest, &expiredResponse);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, expiredResponse.status().code());
}

TEST(TaskCoordinatorTest, TerminalTaskCountRemainsBounded)
{
    TaskCoordinatorOptions options;
    options.maxTerminalTasks = 2;
    ExecutionCapacity capacity(1);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) {
            ExecutionQueryResult result;
            result.status = ExecutionQueryStatus::kFound;
            result.state = dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED;
            result.progressPercent = 100;
            return result;
        });
    for (int index = 0; index < 3; ++index) {
        dcp::v1::StartTaskRequest request;
        request.set_job_id("job-terminal-" + std::to_string(index));
        request.set_route_key("model/7");
        request.set_payload_json("{}");
        dcp::v1::StartTaskResponse response;
        ASSERT_EQ(WorkerExecutionFailureReason::kNone, coordinator.StartTask(request, &response));
        coordinator.PollOnce();
    }

    int retainedTasks = 0;
    for (int index = 0; index < 3; ++index) {
        dcp::v1::GetTaskRequest request;
        request.set_job_id("job-terminal-" + std::to_string(index));
        dcp::v1::GetTaskResponse response;
        coordinator.GetTask(request, &response);
        retainedTasks += response.status().code() == dcp::v1::OPERATION_CODE_OK ? 1 : 0;
    }
    EXPECT_EQ(2, retainedTasks);
}

TEST(TaskCoordinatorTest, TerminalResultByteBudgetEvictsOldestRecord)
{
    TaskCoordinatorOptions options;
    options.maxTotalResultBytes = 1;
    ExecutionCapacity capacity(1);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) {
            ExecutionQueryResult result;
            result.status = ExecutionQueryStatus::kFound;
            result.state = dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED;
            result.progressPercent = 100;
            (*result.result.mutable_fields())["value"].set_string_value("retained-result");
            return result;
        });
    dcp::v1::StartTaskRequest startRequest;
    startRequest.set_job_id("job-byte-budget");
    startRequest.set_route_key("model/7");
    startRequest.set_payload_json("{}");
    dcp::v1::StartTaskResponse startResponse;
    ASSERT_EQ(WorkerExecutionFailureReason::kNone, coordinator.StartTask(startRequest, &startResponse));
    coordinator.PollOnce();

    dcp::v1::GetTaskRequest getRequest;
    getRequest.set_job_id(startRequest.job_id());
    dcp::v1::GetTaskResponse getResponse;
    coordinator.GetTask(getRequest, &getResponse);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, getResponse.status().code());
}

TEST(TaskCoordinatorTest, ActiveTaskIsNeverEvictedByTerminalBudgets)
{
    TaskCoordinatorOptions options;
    options.maxTerminalTasks = 0;
    options.maxTotalResultBytes = 0;
    ExecutionCapacity capacity(1);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) { return ExecutionQueryResult{}; });
    dcp::v1::StartTaskRequest startRequest;
    startRequest.set_job_id("job-active-budget");
    startRequest.set_route_key("model/7");
    startRequest.set_payload_json("{}");
    dcp::v1::StartTaskResponse startResponse;
    ASSERT_EQ(WorkerExecutionFailureReason::kNone, coordinator.StartTask(startRequest, &startResponse));

    dcp::v1::GetTaskRequest getRequest;
    getRequest.set_job_id(startRequest.job_id());
    dcp::v1::GetTaskResponse getResponse;
    coordinator.GetTask(getRequest, &getResponse);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, getResponse.status().code());
    EXPECT_EQ(1U, capacity.Capture().activeTasks);
}

TEST(TaskCoordinatorTest, OversizedResultFailsWithoutRetainingResult)
{
    TaskCoordinatorOptions options;
    options.maxResultBytesPerTask = 8;
    ExecutionCapacity capacity(1);
    TaskCoordinator coordinator(
        options, capacity,
        [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
        [](const PluginExecutionTarget&, const std::string&, const std::string&) {
            return ExecutionStartDispatchResult{ExecutionStartDispatchStatus::kAccepted, "ok"};
        },
        [](const PluginExecutionTarget&, const std::string&) {
            ExecutionQueryResult result;
            result.status = ExecutionQueryStatus::kFound;
            result.state = dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED;
            result.progressPercent = 100;
            (*result.result.mutable_fields())["value"].set_string_value(std::string(64, 'x'));
            return result;
        });
    dcp::v1::StartTaskRequest startRequest;
    startRequest.set_job_id("job-oversized-result");
    startRequest.set_route_key("model/7");
    startRequest.set_payload_json("{}");
    dcp::v1::StartTaskResponse startResponse;
    ASSERT_EQ(WorkerExecutionFailureReason::kNone, coordinator.StartTask(startRequest, &startResponse));
    coordinator.PollOnce();

    dcp::v1::GetTaskRequest getRequest;
    getRequest.set_job_id(startRequest.job_id());
    dcp::v1::GetTaskResponse getResponse;
    coordinator.GetTask(getRequest, &getResponse);

    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, getResponse.state());
    EXPECT_EQ("任务结果超过 Worker 保留上限", getResponse.error_message());
    EXPECT_TRUE(getResponse.result().fields().empty());
    EXPECT_EQ(0U, capacity.Capture().activeTasks);
}

}  // namespace
}  // namespace dcp

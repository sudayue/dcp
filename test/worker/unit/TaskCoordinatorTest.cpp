#include <algorithm>
#include <atomic>
#include <chrono>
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
    return {"model/7", "plugin-a", instanceId, "127.0.0.1:9001"};
}

TEST(TaskCoordinatorTest, DuplicateStartKeepsOriginalInstanceAndStartsOnlyOnce)
{
    std::atomic<int> selectionCount{0};
    std::atomic<int> startCount{0};
    TaskCoordinatorOptions options;
    options.pollInterval = std::chrono::milliseconds(5);
    TaskCoordinator coordinator(
        options,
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
    TaskCoordinator coordinator(
        options, [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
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
    TaskCoordinator coordinator(
        options, [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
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
    ASSERT_TRUE(WaitUntil([&]() { return coordinator.ActiveTaskCount() == 0; }, std::chrono::milliseconds(200)));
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
    TaskCoordinator coordinator(
        {}, [](const std::string&) { return std::optional<PluginExecutionTarget>(MakeTarget("instance-a")); },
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
    EXPECT_EQ(0U, coordinator.ActiveTaskCount());
}

}  // namespace
}  // namespace dcp

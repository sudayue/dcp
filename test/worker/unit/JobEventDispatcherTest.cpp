/**
 * @file JobEventDispatcherTest.cpp
 * @brief Worker 任务事件投递器单元测试
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Control/JobEventDispatcher.h"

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

WorkerTaskEvent MakeEvent(std::string jobId, std::uint64_t revision, TaskExecutionState state)
{
    WorkerTaskEvent event;
    event.jobId = std::move(jobId);
    event.eventRevision = revision;
    event.state = state;
    return event;
}

TEST(JobEventDispatcherTest, CoalescesByJobAndRevision)
{
    std::atomic<std::uint64_t> sentRevision{0};
    JobEventDispatcher dispatcher(
        "worker-a", "instance-a", {},
        [&sentRevision](const dcp::v1::ReportJobEventRequest& request, dcp::v1::ReportJobEventResponse* response,
                        std::chrono::milliseconds) {
            sentRevision.store(request.event_revision());
            response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        });
    dispatcher.Enqueue(MakeEvent("job-a", 1, TaskExecutionState::kRunning));
    dispatcher.Enqueue(MakeEvent("job-a", 2, TaskExecutionState::kRunning));
    ASSERT_TRUE(dispatcher.Start());

    EXPECT_TRUE(WaitUntil([&]() { return sentRevision.load() == 2; }, std::chrono::milliseconds(200)));
    dispatcher.Stop();
    EXPECT_EQ(1U, dispatcher.CaptureStats().coalescedEvents);
}

TEST(JobEventDispatcherTest, ProducerDoesNotBlockOnMasterRpc)
{
    std::mutex sendMutex;
    std::condition_variable sendCondition;
    bool sendEntered = false;
    bool allowSendToReturn = false;
    JobEventDispatcher dispatcher("worker-a", "instance-a", {},
                                  [&](const dcp::v1::ReportJobEventRequest&, dcp::v1::ReportJobEventResponse* response,
                                      std::chrono::milliseconds) {
                                      std::unique_lock<std::mutex> lock(sendMutex);
                                      sendEntered = true;
                                      sendCondition.notify_all();
                                      sendCondition.wait(lock, [&]() { return allowSendToReturn; });
                                      response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
                                  });
    ASSERT_TRUE(dispatcher.Start());
    dispatcher.Enqueue(MakeEvent("job-blocking", 1, TaskExecutionState::kRunning));
    {
        std::unique_lock<std::mutex> lock(sendMutex);
        sendCondition.wait(lock, [&]() { return sendEntered; });
    }

    const auto enqueueStartedAt = std::chrono::steady_clock::now();
    dispatcher.Enqueue(MakeEvent("job-other", 1, TaskExecutionState::kRunning));
    const auto enqueueElapsed = std::chrono::steady_clock::now() - enqueueStartedAt;

    EXPECT_LT(enqueueElapsed, std::chrono::milliseconds(20));
    {
        std::lock_guard<std::mutex> lock(sendMutex);
        allowSendToReturn = true;
    }
    sendCondition.notify_all();
    dispatcher.Stop();
}

TEST(JobEventDispatcherTest, StopFlushPropagatesBoundedRpcDeadline)
{
    JobEventDispatcherOptions options;
    options.rpcTimeout = std::chrono::milliseconds(20);
    options.stopFlushBudget = std::chrono::milliseconds(20);
    std::atomic<bool> sendEntered{false};
    JobEventDispatcher dispatcher("worker-a", "instance-a", options,
                                  [&](const dcp::v1::ReportJobEventRequest&, dcp::v1::ReportJobEventResponse* response,
                                      std::chrono::milliseconds timeout) {
                                      sendEntered.store(true);
                                      std::this_thread::sleep_for(timeout);
                                      response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
                                  });
    ASSERT_TRUE(dispatcher.Start());
    dispatcher.Enqueue(MakeEvent("job-deadline", 1, TaskExecutionState::kRunning));
    ASSERT_TRUE(WaitUntil([&]() { return sendEntered.load(); }, std::chrono::milliseconds(100)));

    const auto stopStartedAt = std::chrono::steady_clock::now();
    dispatcher.Stop();
    const auto stopElapsed = std::chrono::steady_clock::now() - stopStartedAt;

    EXPECT_LT(stopElapsed, std::chrono::milliseconds(60));
}

TEST(JobEventDispatcherTest, StopFlushUsesRemainingBudgetForLaterRpc)
{
    JobEventDispatcherOptions options;
    options.rpcTimeout = std::chrono::milliseconds(30);
    options.stopFlushBudget = std::chrono::milliseconds(30);
    std::mutex timeoutMutex;
    std::vector<std::chrono::milliseconds> observedTimeouts;
    std::atomic<bool> firstSendEntered{false};
    JobEventDispatcher dispatcher("worker-a", "instance-a", options,
                                  [&](const dcp::v1::ReportJobEventRequest&, dcp::v1::ReportJobEventResponse* response,
                                      std::chrono::milliseconds timeout) {
                                      {
                                          std::lock_guard<std::mutex> lock(timeoutMutex);
                                          observedTimeouts.push_back(timeout);
                                      }
                                      if (!firstSendEntered.exchange(true)) {
                                          std::this_thread::sleep_for(std::chrono::milliseconds(20));
                                      } else {
                                          std::this_thread::sleep_for(timeout);
                                      }
                                      response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
                                  });
    dispatcher.Enqueue(MakeEvent("job-first", 1, TaskExecutionState::kRunning));
    dispatcher.Enqueue(MakeEvent("job-second", 1, TaskExecutionState::kRunning));
    ASSERT_TRUE(dispatcher.Start());
    ASSERT_TRUE(WaitUntil([&]() { return firstSendEntered.load(); }, std::chrono::milliseconds(100)));

    dispatcher.Stop();

    std::lock_guard<std::mutex> lock(timeoutMutex);
    ASSERT_EQ(2U, observedTimeouts.size());
    EXPECT_EQ(std::chrono::milliseconds(30), observedTimeouts.front());
    EXPECT_LT(observedTimeouts.back(), observedTimeouts.front());
}

TEST(JobEventDispatcherTest, QueueRemainsBoundedDuringMasterOutage)
{
    JobEventDispatcherOptions options;
    options.maxPendingJobs = 3;
    options.retryDelay = std::chrono::milliseconds(20);
    JobEventDispatcher dispatcher(
        "worker-a", "instance-a", options,
        [](const dcp::v1::ReportJobEventRequest&, dcp::v1::ReportJobEventResponse* response,
           std::chrono::milliseconds) { response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE); });
    ASSERT_TRUE(dispatcher.Start());
    for (int index = 0; index < 20; ++index) {
        dispatcher.Enqueue(MakeEvent("job-" + std::to_string(index), 1, TaskExecutionState::kRunning));
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    const JobEventDispatcherStats stats = dispatcher.CaptureStats();
    EXPECT_LE(stats.pendingJobs, options.maxPendingJobs);
    EXPECT_GT(stats.droppedEvents, 0U);
    dispatcher.Stop();
}

TEST(JobEventDispatcherTest, TerminalEventEvictsNonTerminalWhenQueueIsFull)
{
    JobEventDispatcherOptions options;
    options.maxPendingJobs = 2;
    std::mutex sentMutex;
    std::vector<std::string> sentJobs;
    JobEventDispatcher dispatcher("worker-a", "instance-a", options,
                                  [&](const dcp::v1::ReportJobEventRequest& request,
                                      dcp::v1::ReportJobEventResponse* response, std::chrono::milliseconds) {
                                      std::lock_guard<std::mutex> lock(sentMutex);
                                      sentJobs.push_back(request.job_id());
                                      response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
                                  });
    dispatcher.Enqueue(MakeEvent("job-running-a", 1, TaskExecutionState::kRunning));
    dispatcher.Enqueue(MakeEvent("job-running-b", 1, TaskExecutionState::kRunning));
    dispatcher.Enqueue(MakeEvent("job-terminal", 1, TaskExecutionState::kSucceeded));
    ASSERT_TRUE(dispatcher.Start());
    ASSERT_TRUE(WaitUntil(
        [&]() {
            std::lock_guard<std::mutex> lock(sentMutex);
            return sentJobs.size() == 2;
        },
        std::chrono::milliseconds(200)));
    dispatcher.Stop();

    std::lock_guard<std::mutex> lock(sentMutex);
    EXPECT_NE(sentJobs.end(), std::find(sentJobs.begin(), sentJobs.end(), "job-terminal"));
    EXPECT_EQ(1U, dispatcher.CaptureStats().droppedEvents);
}

}  // namespace
}  // namespace dcp

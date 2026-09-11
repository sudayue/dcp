/**
 * @file JobServiceTest.cpp
 * @brief JobService 单次同步链与有界异步执行测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <future>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#include <gtest/gtest.h>
#include <unistd.h>

#include "Job/JobRegistry.h"
#include "Job/JobService.h"
#include "Runtime/RuntimeDb.h"
#include "Worker/WorkerService.h"

namespace dcp {
namespace {

class JobServiceTest : public ::testing::Test
{
protected:
    void RegisterRoute(WorkerService& service, const std::string& endpoint = "worker-a",
                       const std::string& instanceId = "worker-session-a", std::uint32_t capacity = 4)
    {
        ASSERT_TRUE(service.RegisterWorkerV2(endpoint, instanceId, capacity).accepted);
        WorkerPluginReport report;
        report.session = {endpoint, instanceId};
        report.plugins.push_back({PluginKey{PluginType::kModel, "", 7}, "测试模型"});
        ASSERT_TRUE(service.ApplyPluginReport(report).accepted);
    }

    static JobExecutionPort MakePort(
        std::function<CalculateResult(const WorkerDispatchTarget&, const CalculateCommand&)> calculate)
    {
        JobExecutionPort port;
        port.calculate = std::move(calculate);
        return port;
    }

    static std::optional<JobRecord> WaitForTerminal(JobService& service, const std::string& jobId)
    {
        for (int attempt = 0; attempt < 500; ++attempt) {
            const auto record = service.GetJob(jobId);
            if (record.has_value() && (record->state == JobState::kSucceeded || record->state == JobState::kFailed)) {
                return record;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return service.GetJob(jobId);
    }

    // pid 后缀避免残留旧库跨进程污染断言（对齐 MasterControlV2RpcTest 做法）
    const std::string m_databasePath = "/tmp/dcp_test_job_service_" + std::to_string(getpid()) + ".db";
    RuntimeDb m_runtimeDb{RuntimeDbOptions{m_databasePath, "master"}};
};

TEST_F(JobServiceTest, RejectsInvalidOrNotStartedRequestWithoutCreatingJob)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    JobService service(registry, workers, MakePort([](const WorkerDispatchTarget&, const CalculateCommand&) {
                           return CalculateResult{};
                       }));

    EXPECT_EQ(JobStartCode::kInvalidArgument, service.StartJob("bad route", "{}").code);
    EXPECT_EQ(JobStartCode::kInvalidArgument, service.StartJob("model/7", "[]").code);
    EXPECT_EQ(JobStartCode::kUnavailable, service.StartJob("model/7", "{}").code);
    EXPECT_EQ(0U, service.JobCount());
}

TEST_F(JobServiceTest, AcceptedAsyncJobCallsRunOnceAndStoresSuccess)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers);
    std::atomic<int> calls{0};
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const CalculateCommand& command) {
                           calls.fetch_add(1, std::memory_order_relaxed);
                           EXPECT_EQ("model/7", command.routeKey);
                           EXPECT_EQ(R"({"input":1})", command.payloadJson);
                           return CalculateResult{WorkerCallStatus::kOk, R"({"result":2})", "ok"};
                       }));
    ASSERT_TRUE(service.Start());

    const RouteJobStartResult started = service.StartJob("model/7", R"({"input":1})");
    ASSERT_EQ(JobStartCode::kOk, started.code);
    ASSERT_FALSE(started.jobId.empty());
    const auto completed = WaitForTerminal(service, started.jobId);

    ASSERT_TRUE(completed.has_value());
    EXPECT_EQ(JobState::kSucceeded, completed->state);
    EXPECT_EQ(R"({"result":2})", completed->resultJson);
    EXPECT_EQ(1, calls.load(std::memory_order_relaxed));
}

TEST_F(JobServiceTest, AcceptedTransportFailureBecomesQueryableFailedWithoutRetry)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers);
    std::atomic<int> calls{0};
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const CalculateCommand&) {
                           calls.fetch_add(1, std::memory_order_relaxed);
                           return CalculateResult{WorkerCallStatus::kTransportFailure, "", "模拟传输失败"};
                       }));
    ASSERT_TRUE(service.Start());

    const RouteJobStartResult started = service.StartJob("model/7", "{}");
    ASSERT_EQ(JobStartCode::kOk, started.code);
    const auto completed = WaitForTerminal(service, started.jobId);

    ASSERT_TRUE(completed.has_value());
    EXPECT_EQ(JobState::kFailed, completed->state);
    EXPECT_EQ("模拟传输失败", completed->errorMessage);
    EXPECT_EQ(1, calls.load(std::memory_order_relaxed));
}

TEST_F(JobServiceTest, OldInstanceMismatchCannotEvictReplacementWorker)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers, "worker-a", "old-instance");
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget& target, const CalculateCommand&) {
                           EXPECT_EQ("old-instance", target.workerInstanceId);
                           RegisterRoute(workers, "worker-a", "new-instance");
                           return CalculateResult{WorkerCallStatus::kInstanceMismatch, {}, "实例失配"};
                       }));
    ASSERT_TRUE(service.Start());
    EXPECT_EQ(WorkerCallStatus::kInstanceMismatch, service.Run("model/7", "{}").status);
    auto reservation = workers.ReserveWorker("model/7");
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(reservation));
    EXPECT_EQ("new-instance", std::get<WorkerReservation>(reservation).Target().workerInstanceId);
}

TEST_F(JobServiceTest, NonConnectionFailuresPreserveWorkerSession)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers);
    WorkerCallStatus injected = WorkerCallStatus::kUnavailable;
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const CalculateCommand&) {
                           return CalculateResult{injected, {}, "注入失败"};
                       }));
    ASSERT_TRUE(service.Start());
    for (const auto status :
         {WorkerCallStatus::kUnavailable, WorkerCallStatus::kTimeout, WorkerCallStatus::kRejected}) {
        injected = status;
        EXPECT_EQ(status, service.Run("model/7", "{}").status);
        EXPECT_TRUE(std::holds_alternative<WorkerReservation>(workers.ReserveWorker("model/7")));
    }
    injected = WorkerCallStatus::kTransportFailure;
    EXPECT_EQ(injected, service.Run("model/7", "{}").status);
    EXPECT_TRUE(std::holds_alternative<ReserveFailure>(workers.ReserveWorker("model/7")));
}

TEST_F(JobServiceTest, MissingRouteIsAcceptedThenObservedAsFailed)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    JobService service(registry, workers, MakePort([](const WorkerDispatchTarget&, const CalculateCommand&) {
                           return CalculateResult{};
                       }));
    ASSERT_TRUE(service.Start());

    const RouteJobStartResult started = service.StartJob("model/7", "{}");
    ASSERT_EQ(JobStartCode::kOk, started.code);
    const auto completed = WaitForTerminal(service, started.jobId);

    ASSERT_TRUE(completed.has_value());
    EXPECT_EQ(JobState::kFailed, completed->state);
    EXPECT_EQ("route_key 没有可用 Worker", completed->errorMessage);
}

TEST_F(JobServiceTest, QueueFullRejectsBeforeAcceptanceAndRemovesPendingRecord)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers, "worker-a", "instance-a", 3);
    std::mutex mutex;
    std::condition_variable condition;
    bool firstEntered = false;
    bool releaseFirst = false;
    JobServiceOptions options;
    options.executor = {1, 1};
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const CalculateCommand&) {
                           std::unique_lock<std::mutex> lock(mutex);
                           firstEntered = true;
                           condition.notify_all();
                           condition.wait(lock, [&]() { return releaseFirst; });
                           return CalculateResult{WorkerCallStatus::kOk, "{}", "ok"};
                       }),
                       options);
    ASSERT_TRUE(service.Start());

    const RouteJobStartResult first = service.StartJob("model/7", "{}");
    ASSERT_EQ(JobStartCode::kOk, first.code);
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(1), [&]() { return firstEntered; }));
    }
    const RouteJobStartResult queued = service.StartJob("model/7", "{}");
    ASSERT_EQ(JobStartCode::kOk, queued.code);
    const RouteJobStartResult rejected = service.StartJob("model/7", "{}");
    EXPECT_EQ(JobStartCode::kUnavailable, rejected.code);
    EXPECT_TRUE(rejected.jobId.empty());
    EXPECT_EQ(2U, service.JobCount());

    {
        std::lock_guard<std::mutex> lock(mutex);
        releaseFirst = true;
    }
    condition.notify_all();
}

TEST_F(JobServiceTest, StopFailsQueuedJobAndWaitsForRunningJob)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers, "worker-a", "instance-a", 2);
    std::mutex mutex;
    std::condition_variable condition;
    bool firstEntered = false;
    bool releaseFirst = false;
    JobServiceOptions options;
    options.executor = {1, 2};
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const CalculateCommand&) {
                           std::unique_lock<std::mutex> lock(mutex);
                           firstEntered = true;
                           condition.notify_all();
                           condition.wait(lock, [&]() { return releaseFirst; });
                           return CalculateResult{WorkerCallStatus::kOk, "{}", "ok"};
                       }),
                       options);
    ASSERT_TRUE(service.Start());
    const RouteJobStartResult running = service.StartJob("model/7", "{}");
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(1), [&]() { return firstEntered; }));
    }
    const RouteJobStartResult queued = service.StartJob("model/7", "{}");
    ASSERT_EQ(JobStartCode::kOk, queued.code);

    std::atomic<bool> stopReturned{false};
    std::thread stopper([&]() {
        service.Stop();
        stopReturned.store(true, std::memory_order_release);
    });
    const auto cancelled = WaitForTerminal(service, queued.jobId);
    ASSERT_TRUE(cancelled.has_value());
    EXPECT_EQ(JobState::kFailed, cancelled->state);
    EXPECT_FALSE(stopReturned.load(std::memory_order_acquire));
    {
        std::lock_guard<std::mutex> lock(mutex);
        releaseFirst = true;
    }
    condition.notify_all();
    stopper.join();

    EXPECT_EQ(JobState::kSucceeded, service.GetJob(running.jobId)->state);
    EXPECT_EQ(JobStartCode::kUnavailable, service.StartJob("model/7", "{}").code);
}

TEST_F(JobServiceTest, CalculateExceptionIsContainedForSyncAndAsync)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers);
    JobService service(registry, workers,
                       MakePort([](const WorkerDispatchTarget&, const CalculateCommand&) -> CalculateResult {
                           throw std::runtime_error("模拟 Calculate 异常");
                       }));
    ASSERT_TRUE(service.Start());

    EXPECT_EQ(WorkerCallStatus::kInternal, service.Calculate("model/7", "{}").status);
    const RouteJobStartResult started = service.StartJob("model/7", "{}");
    ASSERT_EQ(JobStartCode::kOk, started.code);
    const auto completed = WaitForTerminal(service, started.jobId);
    ASSERT_TRUE(completed.has_value());
    EXPECT_EQ(JobState::kFailed, completed->state);
    EXPECT_NE(std::string::npos, completed->errorMessage.find("Calculate"));
}

TEST_F(JobServiceTest, RetriesJobIdCollisionAndLifecycleIsIdempotent)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob("collision", "model/7"));
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers);
    std::atomic<int> ids{0};
    JobService service(registry, workers, MakePort([](const WorkerDispatchTarget&, const CalculateCommand&) {
                           return CalculateResult{WorkerCallStatus::kOk, "{}", "ok"};
                       }),
                       {},
                       [&]() { return ids.fetch_add(1, std::memory_order_relaxed) == 0 ? "collision" : "accepted"; });

    EXPECT_TRUE(service.Start());
    EXPECT_TRUE(service.Start());
    const RouteJobStartResult started = service.StartJob("model/7", "{}");
    EXPECT_EQ(JobStartCode::kOk, started.code);
    EXPECT_EQ("accepted", started.jobId);
    service.Stop();
    service.Stop();
    EXPECT_TRUE(service.Start());
    service.Stop();
}

TEST_F(JobServiceTest, RunHoldsReservationUntilCalculateReturns)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers, "worker-a", "instance-a", 1);
    std::mutex mutex;
    std::condition_variable condition;
    bool entered = false;
    bool release = false;
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const CalculateCommand&) {
                           std::unique_lock<std::mutex> lock(mutex);
                           entered = true;
                           condition.notify_all();
                           condition.wait(lock, [&]() { return release; });
                           return CalculateResult{WorkerCallStatus::kOk, "{}", "ok"};
                       }));

    CalculateResult first;
    std::thread caller([&]() { first = service.Run("model/7", "{}"); });
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(1), [&]() { return entered; }));
    }
    EXPECT_EQ(WorkerCallStatus::kUnavailable, service.Run("model/7", "{}").status);
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
    }
    condition.notify_all();
    caller.join();
    EXPECT_EQ(WorkerCallStatus::kOk, first.status);
}

TEST_F(JobServiceTest, InflightCalculationLimitRejectsExcessAndReleasesSlot)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers);
    std::mutex mutex;
    std::condition_variable condition;
    bool firstEntered = false;
    bool releaseFirst = false;
    JobServiceOptions options;
    options.maxInflightCalculations = 1;
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const CalculateCommand&) {
                           std::unique_lock<std::mutex> lock(mutex);
                           firstEntered = true;
                           condition.notify_all();
                           condition.wait(lock, [&]() { return releaseFirst; });
                           return CalculateResult{WorkerCallStatus::kOk, "{}", "ok"};
                       }),
                       options);

    std::thread first([&]() {
        const auto result = service.Calculate("model/7", "{}");
        EXPECT_EQ(WorkerCallStatus::kOk, result.status);
    });
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(1), [&]() { return firstEntered; }));
    }
    // 唯一在途槽位被占：超限同步请求立即拒绝，不进入排队
    const auto rejected = service.Calculate("model/7", "{}");
    EXPECT_EQ(WorkerCallStatus::kUnavailable, rejected.status);

    {
        std::lock_guard<std::mutex> lock(mutex);
        releaseFirst = true;
    }
    condition.notify_all();
    first.join();

    // 槽位随首个请求返回而归还，后续同步请求恢复正常受理
    const auto recovered = service.Calculate("model/7", "{}");
    EXPECT_EQ(WorkerCallStatus::kOk, recovered.status);
}

TEST_F(JobServiceTest, TimeoutDoesNotEvictWorkerSession)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers);
    std::atomic<int> calls{0};
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const CalculateCommand&) {
                           calls.fetch_add(1, std::memory_order_relaxed);
                           return CalculateResult{WorkerCallStatus::kTimeout, "", "模拟超时"};
                       }));

    // 超时是慢而未必死：不得触发会话逐出
    ASSERT_EQ(WorkerCallStatus::kTimeout, service.Calculate("model/7", "{}").status);

    // 第二次调度仍命中同一 Worker，而非 kNotFound
    ASSERT_EQ(WorkerCallStatus::kTimeout, service.Calculate("model/7", "{}").status);
    EXPECT_EQ(2, calls.load(std::memory_order_relaxed));
}

}  // namespace
}  // namespace dcp

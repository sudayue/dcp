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
#include "../../support/AsyncExecution.h"

namespace dcp {

namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionCommand;
using execution_contract::ExecutionOutcome;

ExecutionCommand Command(std::string payloadJson = "{}")
{
    return {*execution_contract::RouteKey::Parse("model/7"), std::move(payloadJson)};
}

execution_contract::RouteKey Route()
{
    return *execution_contract::RouteKey::Parse("model/7");
}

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
        std::function<ExecutionOutcome(const WorkerDispatchTarget&, const ExecutionCommand&)> calculate)
    {
        JobExecutionPort port;
        port.calculate = test::InlineExecution(std::move(calculate));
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
    JobService service(registry, workers, MakePort([](const WorkerDispatchTarget&, const ExecutionCommand&) {
                           return ExecutionOutcome::Failed(ExecutionCode::kInternal, "未执行");
                       }));

    EXPECT_EQ(JobStartCode::kInvalidArgument, service.StartJob("bad route", "{}").code);
    EXPECT_EQ(JobStartCode::kInvalidArgument, service.StartJob("model/7", "[]").code);
    EXPECT_EQ(JobStartCode::kUnavailable, service.StartJob("model/7", "{}").code);
    EXPECT_EQ(0U, service.JobCount());
}

TEST_F(JobServiceTest, RejectsOversizedPayloadBeforeParsing)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers);
    std::atomic<int> calls{0};
    JobServiceOptions options;
    options.maxPayloadBytes = 64;
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const ExecutionCommand&) {
                           calls.fetch_add(1, std::memory_order_relaxed);
                           return ExecutionOutcome::Succeeded("{}", "ok");
                       }),
                       options);
    ASSERT_TRUE(service.Start());

    // 合法 JSON 但超限：按长度廉价拒绝，不解析、不建 Job、不占排队字节预算
    const std::string oversizedPayload = R"({"pad":")" + std::string(4096, 'x') + R"("})";
    const RouteJobStartResult rejected = service.StartJob("model/7", oversizedPayload);
    EXPECT_EQ(JobStartCode::kInvalidArgument, rejected.code);
    EXPECT_EQ("JSON payload 超过大小上限", rejected.message);
    EXPECT_TRUE(rejected.jobId.empty());
    EXPECT_EQ(0U, service.JobCount());

    // 同步入口同样先做长度拒绝，不得依赖北向 HTTP 已做上限校验
    const auto syncRejected = test::Calculate(service, Command(oversizedPayload));
    EXPECT_EQ(ExecutionCode::kInvalidArgument, syncRejected.Code());
    EXPECT_EQ("JSON payload 超过大小上限", syncRejected.Message());
    EXPECT_EQ(0, calls.load(std::memory_order_relaxed));

    // 未超限仍正常受理，证明上限没有误伤合法请求
    EXPECT_EQ(JobStartCode::kOk, service.StartJob("model/7", "{}").code);
    service.Stop();
}

TEST_F(JobServiceTest, RejectsZeroPayloadLimitAtConstruction)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    JobServiceOptions options;
    options.maxPayloadBytes = 0;
    EXPECT_THROW(JobService(registry, workers, MakePort([](const WorkerDispatchTarget&, const ExecutionCommand&) {
                                return ExecutionOutcome::Succeeded("{}", "ok");
                            }),
                            options),
                 std::invalid_argument);

    JobServiceOptions zeroBudget;
    zeroBudget.executor.queueMaxPayloadBytes = 0;
    EXPECT_THROW(JobService(registry, workers, MakePort([](const WorkerDispatchTarget&, const ExecutionCommand&) {
                                return ExecutionOutcome::Succeeded("{}", "ok");
                            }),
                            zeroBudget),
                 std::invalid_argument);
}

TEST_F(JobServiceTest, SyncAndAsyncRetainSameCodeForSameFailure)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers);
    JobService service(registry, workers, MakePort([](const WorkerDispatchTarget&, const ExecutionCommand&) {
                           return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "同一失败");
                       }));
    ASSERT_TRUE(service.Start());

    // 同步入口：执行码直接体现在返回的 outcome 上
    const auto syncOutcome = test::Calculate(service, Command());
    EXPECT_EQ(ExecutionCode::kTimeout, syncOutcome.Code());

    // 异步入口：同一失败必须在终态记录中保留同一执行码，而不是退化为仅剩文案
    const RouteJobStartResult started = service.StartJob("model/7", "{}");
    ASSERT_EQ(JobStartCode::kOk, started.code);
    const auto completed = WaitForTerminal(service, started.jobId);
    ASSERT_TRUE(completed.has_value());
    EXPECT_EQ(JobState::kFailed, completed->state);
    ASSERT_TRUE(completed->executionCode.has_value());
    EXPECT_EQ(ExecutionCode::kTimeout, *completed->executionCode);
    EXPECT_EQ(syncOutcome.Message(), completed->errorMessage);

    service.Stop();
}

TEST_F(JobServiceTest, AcceptedAsyncJobCallsRunOnceAndStoresSuccess)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers);
    std::atomic<int> calls{0};
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const ExecutionCommand& command) {
                           calls.fetch_add(1, std::memory_order_relaxed);
                           EXPECT_EQ("model/7", command.target.Value());
                           EXPECT_EQ(R"({"input":1})", command.payloadJson);
                           return ExecutionOutcome::Succeeded(R"({"result":2})", "ok");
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
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const ExecutionCommand&) {
                           calls.fetch_add(1, std::memory_order_relaxed);
                           return ExecutionOutcome::Failed(ExecutionCode::kTransportFailure, "模拟传输失败");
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
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget& target, const ExecutionCommand&) {
                           EXPECT_EQ("old-instance", target.workerInstanceId);
                           RegisterRoute(workers, "worker-a", "new-instance");
                           return ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "实例失配");
                       }));
    ASSERT_TRUE(service.Start());
    EXPECT_EQ(ExecutionCode::kInstanceMismatch, test::Calculate(service, Command()).Code());
    auto reservation = workers.ReserveWorker(Route());
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(reservation));
    EXPECT_EQ("new-instance", std::get<WorkerReservation>(reservation).Target().workerInstanceId);
}

TEST_F(JobServiceTest, NonConnectionFailuresPreserveWorkerSession)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers);
    ExecutionCode injected = ExecutionCode::kUnavailable;
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const ExecutionCommand&) {
                           return ExecutionOutcome::Failed(injected, "注入失败");
                       }));
    ASSERT_TRUE(service.Start());
    for (const auto status : {ExecutionCode::kUnavailable, ExecutionCode::kTimeout, ExecutionCode::kExecutionFailed}) {
        injected = status;
        EXPECT_EQ(status, test::Calculate(service, Command()).Code());
        EXPECT_TRUE(std::holds_alternative<WorkerReservation>(workers.ReserveWorker(Route())));
    }
    injected = ExecutionCode::kTransportFailure;
    EXPECT_EQ(injected, test::Calculate(service, Command()).Code());
    EXPECT_TRUE(std::holds_alternative<ReserveFailure>(workers.ReserveWorker(Route())));
}

TEST_F(JobServiceTest, MissingRouteIsAcceptedThenObservedAsFailed)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    JobService service(registry, workers, MakePort([](const WorkerDispatchTarget&, const ExecutionCommand&) {
                           return ExecutionOutcome::Failed(ExecutionCode::kInternal, "未执行");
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
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const ExecutionCommand&) {
                           std::unique_lock<std::mutex> lock(mutex);
                           firstEntered = true;
                           condition.notify_all();
                           condition.wait(lock, [&]() { return releaseFirst; });
                           return ExecutionOutcome::Succeeded("{}", "ok");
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
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const ExecutionCommand&) {
                           std::unique_lock<std::mutex> lock(mutex);
                           firstEntered = true;
                           condition.notify_all();
                           condition.wait(lock, [&]() { return releaseFirst; });
                           return ExecutionOutcome::Succeeded("{}", "ok");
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
                       MakePort([](const WorkerDispatchTarget&, const ExecutionCommand&) -> ExecutionOutcome {
                           throw std::runtime_error("模拟 Calculate 异常");
                       }));
    ASSERT_TRUE(service.Start());

    EXPECT_EQ(ExecutionCode::kInternal, test::Calculate(service, Command()).Code());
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
    JobService service(registry, workers, MakePort([](const WorkerDispatchTarget&, const ExecutionCommand&) {
                           return ExecutionOutcome::Succeeded("{}", "ok");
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

TEST_F(JobServiceTest, ExecuteHoldsReservationUntilCalculateReturns)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers, "worker-a", "instance-a", 1);
    std::mutex mutex;
    std::condition_variable condition;
    bool entered = false;
    bool release = false;
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const ExecutionCommand&) {
                           std::unique_lock<std::mutex> lock(mutex);
                           entered = true;
                           condition.notify_all();
                           condition.wait(lock, [&]() { return release; });
                           return ExecutionOutcome::Succeeded("{}", "ok");
                       }));

    ASSERT_TRUE(service.Start());
    ExecutionOutcome first = ExecutionOutcome::Failed(ExecutionCode::kInternal, "未执行");
    std::thread caller([&]() { first = test::Calculate(service, Command()); });
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(1), [&]() { return entered; }));
    }
    EXPECT_EQ(ExecutionCode::kUnavailable, test::Calculate(service, Command()).Code());
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
    }
    condition.notify_all();
    caller.join();
    EXPECT_EQ(ExecutionCode::kSucceeded, first.Code());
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
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const ExecutionCommand&) {
                           std::unique_lock<std::mutex> lock(mutex);
                           firstEntered = true;
                           condition.notify_all();
                           condition.wait(lock, [&]() { return releaseFirst; });
                           return ExecutionOutcome::Succeeded("{}", "ok");
                       }),
                       options);
    // 必须显式 Start：准入闸门关闭时 Calculate 应被拒。本用例之前未调 Start 却能跑通，
    // 正是因为它依赖了 DCP-10 的缺陷（Calculate 不检查生命周期与准入）
    ASSERT_TRUE(service.Start());

    std::thread first([&]() {
        const auto result = test::Calculate(service, Command());
        EXPECT_EQ(ExecutionCode::kSucceeded, result.Code());
    });
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(1), [&]() { return firstEntered; }));
    }
    // 唯一在途槽位被占：超限同步请求立即拒绝，不进入排队
    const auto rejected = test::Calculate(service, Command());
    EXPECT_EQ(ExecutionCode::kUnavailable, rejected.Code());

    {
        std::lock_guard<std::mutex> lock(mutex);
        releaseFirst = true;
    }
    condition.notify_all();
    first.join();

    // 槽位随首个请求返回而归还，后续同步请求恢复正常受理
    const auto recovered = test::Calculate(service, Command());
    EXPECT_EQ(ExecutionCode::kSucceeded, recovered.Code());
}

TEST_F(JobServiceTest, TimeoutDoesNotEvictWorkerSession)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers);
    std::atomic<int> calls{0};
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const ExecutionCommand&) {
                           calls.fetch_add(1, std::memory_order_relaxed);
                           return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "模拟超时");
                       }));
    // 同 InflightCalculationLimit…：本用例之前未调 Start 却能跑通，也是依赖了 DCP-10 缺陷
    ASSERT_TRUE(service.Start());

    // 超时是慢而未必死：不得触发会话逐出
    ASSERT_EQ(ExecutionCode::kTimeout, test::Calculate(service, Command()).Code());

    // 第二次调度仍命中同一 Worker，而非 kNotFound
    ASSERT_EQ(ExecutionCode::kTimeout, test::Calculate(service, Command()).Code());
    EXPECT_EQ(2, calls.load(std::memory_order_relaxed));
}

TEST_F(JobServiceTest, CalculateRejectedBeforeStartAndAfterStop)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers);
    std::atomic<int> calls{0};
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const ExecutionCommand&) {
                           calls.fetch_add(1, std::memory_order_relaxed);
                           return ExecutionOutcome::Succeeded("{}", "ok");
                       }));

    // 未启动：准入闸门关闭，同步入口同样被拒（改动前 Calculate 不检查 accepting，
    // 因此公开 Run 可绕过生命周期与限流）
    EXPECT_EQ(ExecutionCode::kUnavailable, test::Calculate(service, Command()).Code());
    EXPECT_EQ(0, calls.load(std::memory_order_relaxed));

    ASSERT_TRUE(service.Start());
    EXPECT_EQ(ExecutionCode::kSucceeded, test::Calculate(service, Command()).Code());
    EXPECT_EQ(1, calls.load(std::memory_order_relaxed));

    service.Stop();
    // 停止后闸门已关：同步与异步入口均不再受理，且执行端口不被调用
    EXPECT_EQ(ExecutionCode::kUnavailable, test::Calculate(service, Command()).Code());
    EXPECT_EQ(JobStartCode::kUnavailable, service.StartJob("model/7", "{}").code);
    EXPECT_EQ(1, calls.load(std::memory_order_relaxed));
    // Stop 与 StartJob 竞争后不得遗留孤儿 Pending 记录（受理失败就不建记录）
    EXPECT_EQ(0U, service.JobCount());

    // Stop 幂等，且幂等调用后闸门仍为关闭
    service.Stop();
    EXPECT_EQ(ExecutionCode::kUnavailable, test::Calculate(service, Command()).Code());
    EXPECT_EQ(1, calls.load(std::memory_order_relaxed));
}

TEST_F(JobServiceTest, StopWaitsForInflightCalculations)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers);
    std::mutex mutex;
    std::condition_variable condition;
    bool entered = false;
    bool release = false;
    JobServiceOptions options;
    options.stopDrainTimeout = std::chrono::milliseconds(5000);
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const ExecutionCommand&) {
                           std::unique_lock<std::mutex> lock(mutex);
                           entered = true;
                           condition.notify_all();
                           condition.wait(lock, [&]() { return release; });
                           return ExecutionOutcome::Succeeded("{}", "ok");
                       }),
                       options);
    ASSERT_TRUE(service.Start());

    std::thread caller([&]() { EXPECT_EQ(ExecutionCode::kSucceeded, test::Calculate(service, Command()).Code()); });
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(2), [&]() { return entered; }));
    }
    EXPECT_EQ(1U, service.InflightCalculationCount());

    std::atomic<bool> stopReturned{false};
    std::thread stopper([&]() {
        service.Stop();
        stopReturned.store(true, std::memory_order_release);
    });
    // 已 admitted 的同步计算尚未退出：Stop 必须等待，不得提前返回
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    EXPECT_FALSE(stopReturned.load(std::memory_order_acquire));
    // 等待期间新请求立即被拒（闸门已关）而不是排队
    EXPECT_EQ(ExecutionCode::kUnavailable, test::Calculate(service, Command()).Code());

    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
    }
    condition.notify_all();
    caller.join();
    stopper.join();
    EXPECT_TRUE(stopReturned.load(std::memory_order_acquire));
    EXPECT_EQ(0U, service.InflightCalculationCount());
}

TEST_F(JobServiceTest, StopContinuesWaitingAfterDrainDiagnostic)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers);
    std::mutex mutex;
    std::condition_variable condition;
    bool entered = false;
    bool release = false;
    JobServiceOptions options;
    options.stopDrainTimeout = std::chrono::milliseconds(50);
    JobService service(registry, workers, MakePort([&](const WorkerDispatchTarget&, const ExecutionCommand&) {
                           std::unique_lock<std::mutex> lock(mutex);
                           entered = true;
                           condition.notify_all();
                           condition.wait(lock, [&]() { return release; });
                           return ExecutionOutcome::Succeeded("{}", "ok");
                       }),
                       options);
    ASSERT_TRUE(service.Start());

    std::thread caller([&]() { test::Calculate(service, Command()); });
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(2), [&]() { return entered; }));
    }

    auto stopped = std::async(std::launch::async, [&] { service.Stop(); });
    EXPECT_EQ(std::future_status::timeout, stopped.wait_for(std::chrono::milliseconds(100)));
    EXPECT_EQ(1U, service.InflightCalculationCount());
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
    }
    condition.notify_all();
    caller.join();
    stopped.get();
    EXPECT_EQ(0U, service.InflightCalculationCount());
}

TEST_F(JobServiceTest, AsyncReturnKeepsReservationAndPermitThroughCompletionTail)
{
    JobRegistry registry;
    WorkerService workers({}, m_runtimeDb);
    RegisterRoute(workers, "worker-a", "instance-a", 1);
    std::promise<execution_contract::ExecutionDone> dispatched;
    JobExecutionPort port;
    port.calculate = [&](WorkerDispatchTarget, ExecutionCommand, execution_contract::ExecutionDone done) {
        dispatched.set_value(std::move(done));
    };
    JobServiceOptions options;
    options.maxInflightCalculations = 1;
    JobService service(registry, workers, std::move(port), options);
    ASSERT_TRUE(service.Start());
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    service.CalculateAsync(Command(), [&](ExecutionOutcome result) {
        EXPECT_TRUE(result.IsSucceeded());
        entered.set_value();
        released.wait();
    });
    auto done = dispatched.get_future().get();
    EXPECT_EQ(1U, service.InflightCalculationCount());
    EXPECT_EQ(ExecutionCode::kUnavailable, test::Calculate(service, Command()).Code());
    std::thread completing([done = std::move(done)]() mutable { done(ExecutionOutcome::Succeeded("{}", "完成")); });
    entered.get_future().wait();
    EXPECT_TRUE(std::holds_alternative<ReserveFailure>(workers.ReserveWorker(Route())));
    service.Close();
    EXPECT_EQ(JobStartCode::kUnavailable, service.StartJob("model/7", "{}").code);
    auto stopped = std::async(std::launch::async, [&] { service.Stop(); });
    EXPECT_EQ(std::future_status::timeout, stopped.wait_for(std::chrono::milliseconds(20)));
    release.set_value();
    completing.join();
    stopped.get();
    EXPECT_EQ(0U, service.InflightCalculationCount());
    EXPECT_TRUE(std::holds_alternative<WorkerReservation>(workers.ReserveWorker(Route())));
}

}  // namespace
}  // namespace dcp

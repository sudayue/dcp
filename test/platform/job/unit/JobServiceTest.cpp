#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

#include "contracts/PluginRegistration.h"
#include "infra/identity/Uuid.h"
#include "job/JobService.h"
#include "node/NodeService.h"
#include "projection/RuntimeDb.h"
#include "support/InvocationTestSupport.h"
#include "support/JobTestSupport.h"
#include "support/NativeTaskTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/RootCallTestSupport.h"
#include "support/ScopeExit.h"
#include "transport/TaskExecution.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using dcp::BoundExecution;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionDone;
using execution_contract::ExecutionOutcome;
class JobServiceTest : public ::testing::Test
{
protected:
    struct Call
    {
        Call(BoundExecution execution, ExecutionDone completion)
            : invocation(std::move(execution))
            , done(std::move(completion))
        {
        }
        Call(const Call&) = delete;
        Call& operator=(const Call&) = delete;
        Call(Call&& other) noexcept
            : invocation(std::move(other.invocation))
            , done(std::exchange(other.done, {}))
        {
        }
        Call& operator=(Call&& other) noexcept
        {
            if (this != &other) {
                RejectAbandoned();
                invocation = std::move(other.invocation);
                done = std::exchange(other.done, {});
            }
            return *this;
        }
        ~Call() { RejectAbandoned(); }
        void RejectAbandoned() noexcept
        {
            if (!done) {
                return;
            }
            try {
                auto completion = std::exchange(done, {});
                completion(ExecutionOutcome::Rejected(ExecutionCode::kStopping, "测试调用句柄在完成前释放"));
            } catch (...) {
                test::RequireTestDrain(false, "测试调用句柄的完成通知");
            }
        }
        BoundExecution invocation;
        ExecutionDone done;
    };
    enum class SetupStage
    {
        kRegistry,
        kProjection,
        kWorkers,
        kCoordinator,
        kRunning,
    };
    std::optional<SetupStage> m_failSetupAfter;
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-job-service-" + GenerateUuidV4());
        JobRegistryOptions registryOptions;
        if (m_useColdResults) {
            storage::FileStoreOptions files;
            files.directory = m_directory / "results";
            files.maxTotalSize = 8;
            files.maxFileSize = 8;
            files.minFreeSize = 0;
            m_resultFiles = std::make_shared<storage::FileStore>(files);
            registryOptions.resultFiles = m_resultFiles;
            registryOptions.maxHotResults = 0;
            registryOptions.maxHotResultBytes = 0;
        }

        registryOptions.clockNow = [this] {
            if (m_inResultCompletion && m_failNextCompletionClock.exchange(false)) {
                throw std::runtime_error("故意中断完整结果的最终时钟采样");
            }
            return JobTimePoint::clock::now();
        };
        m_jobs = std::make_unique<JobRegistry>(registryOptions);
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kRegistry) << "故意中断夹具装配";
        RuntimeDbOptions dbOptions;
        dbOptions.dbPath = m_directory / "runtime.db";
        m_db = std::make_unique<RuntimeDb>(dbOptions);
        ASSERT_EQ(m_db->Initialize(1), RuntimeDbInitResult::kReady);
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kProjection) << "故意中断夹具装配";
        NodeServiceOptions workerOptions;
        workerOptions.heartbeatTimeout = 10s;
        m_workers = std::make_unique<NodeService>(workerOptions);
        // 目录只预留存活会话；本夹具用单会话容量验证 Job 等待真实容量归还。
        ASSERT_TRUE(m_workers->RegisterNode(m_session.endpoint, m_session.instanceId, 1).accepted);
        Report({test::MakeJobDescriptor()});
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kWorkers) << "故意中断夹具装配";
        TaskExecutionPort port;
        port = [this](
                   NodeDispatchTarget target, BoundExecution invocation, TaskPayloadReceiverFactory receiver,
                   TaskDone done
               ) {
            ++m_calls;
            std::lock_guard<std::mutex> lock(m_mutex);
            const auto taskId = invocation.assignment.binding.taskId;
            const auto nodeInstanceId = target.nodeInstanceId;
            auto completion = [this, taskId, nodeInstanceId, done = std::move(done),
                               receiver = std::move(receiver)](ExecutionOutcome outcome) mutable {
                const auto code = outcome.Code();
                auto result = test::DeliverTaskResult(std::move(outcome), receiver);
                {
                    // 接收完整后才开放本线程的失败注入，避免后台清扫或接收期限采样抢先触发。
                    const auto previous = std::exchange(m_inResultCompletion, true);
                    test::ScopeExit restoreClock([previous] { m_inResultCompletion = previous; });
                    done(std::move(result));
                }
                m_coordinator->ReportExecutionState(
                    {taskId, execution_contract::ExecutionPhase::kDrained, code, {}, {}}, nodeInstanceId
                );
            };
            m_pending.push_back({std::move(invocation), std::move(completion)});
            m_condition.notify_all();
        };
        JobServiceOptions options;

        options.executor.queueCapacity = 4;
        options.executor.queueMaxPayloadSize = 64;
        options.maxPayloadSize = 64;
        options.maxResultSize = 1024;
        options.sweepInterval = 1ms;
        m_coordinator = std::make_unique<TaskCoordinator>(GenerateUuidV4(), *m_workers, std::move(port));
        m_service = std::make_unique<JobService>(*m_jobs, *m_coordinator, *m_workers, options);
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kCoordinator) << "故意中断夹具装配";
        m_workers->SetCapacityChanged([this] {
            m_coordinator->NotifyCapacityChanged();
            m_service->NotifyCapacityChanged();
        });
        ASSERT_TRUE(m_service->Start());
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kRunning) << "故意中断夹具装配";
    }
    void TearDown() override
    {
        if (m_service) {
            m_service->Close();
            std::vector<Call> pending;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                pending.swap(m_pending);
            }
            for (auto& call : pending) {
                call.RejectAbandoned();
            }
            m_service->Stop();
        }
        if (m_workers) {
            m_workers->SetCapacityChanged({});
        }
        m_service.reset();
        m_coordinator.reset();
        m_workers.reset();
        m_db.reset();
        m_jobs.reset();
        m_resultFiles.reset();
        std::filesystem::remove_all(m_directory);
    }
    void Report(std::vector<PluginAdvertisement> descriptors)
    {
        static std::atomic<std::uint64_t> sequence{0};
        NodePluginReport report;
        report.reportSequence = ++sequence;
        report.session = m_session;
        for (std::size_t index = 0; index < descriptors.size(); ++index) {
            report.instances.push_back(test::AdvertisePlugin(std::move(descriptors[index]), m_session.instanceId, index)
            );
        }
        ASSERT_TRUE(m_workers->ApplyReleaseReport(report).accepted);
    }
    Call WaitCall()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (!m_condition.wait_for(lock, 3s, [this] { return !m_pending.empty(); })) {
            throw std::runtime_error("未收到 Job 派发");
        }
        auto call = std::move(m_pending.front());
        m_pending.erase(m_pending.begin());
        return call;
    }
    JobStartResult Submit(std::string bytes = "input", std::chrono::milliseconds timeout = 3s)
    {
        return m_service->StartJob(test::PrepareRootCall(
            *m_workers, test::MakeJobInvocation(std::move(bytes)), JobTimePoint::clock::now() + timeout
        ));
    }
    RootInvocationRequest RootRequest(std::string bytes = "input", std::chrono::milliseconds timeout = 3s)
    {
        RootInvocationRequest request;
        request.pluginId = "test.binary";
        request.inputEncoding = PayloadEncoding::kProtobuf;
        request.inputData = std::move(bytes);
        request.deadline = JobTimePoint::clock::now() + timeout;
        return request;
    }
    JobRecord WaitState(const std::string& id, JobState state)
    {
        const auto limit = JobTimePoint::clock::now() + 3s;
        while (JobTimePoint::clock::now() < limit) {
            const auto record = m_service->GetJob(id);
            if (record && record->State() == state) {
                return *record;
            }
            std::this_thread::sleep_for(1ms);
        }
        throw std::runtime_error("Job 未达到预期状态");
    }
    void Finish(Call& call, ExecutionOutcome outcome)
    {
        auto done = std::exchange(call.done, {});
        // 真实完成后不再读取输入，先释放测试执行端持有的正文。
        call.invocation.input.Release();
        done(std::move(outcome));
    }
    void AbortWhileCallOwned()
    {
        auto call = WaitCall();
        FAIL() << "故意中断持有派发的测试";
    }
    const NodeSessionIdentity m_session{"127.0.0.1:1", "00000000-0000-4000-8000-000000000002"};
    std::filesystem::path m_directory;
    std::unique_ptr<JobRegistry> m_jobs;
    bool m_useColdResults = false;
    std::shared_ptr<storage::FileStore> m_resultFiles;
    std::unique_ptr<RuntimeDb> m_db;
    std::unique_ptr<NodeService> m_workers;
    std::unique_ptr<TaskCoordinator> m_coordinator;
    std::unique_ptr<JobService> m_service;

    inline static thread_local bool m_inResultCompletion = false;
    std::atomic<bool> m_failNextCompletionClock{false};
    std::atomic<int> m_calls{0};
    std::mutex m_mutex;
    std::condition_variable m_condition;
    std::vector<Call> m_pending;
};
class ColdResultJobServiceTest : public JobServiceTest
{
protected:
    void SetUp() override
    {
        m_useColdResults = true;
        JobServiceTest::SetUp();
        if (!HasFatalFailure()) {
            ASSERT_FALSE(m_resultFiles->Reserve("occupied", 8));
        }
    }
    bool WaitForStorage()
    {
        const auto deadline = std::chrono::steady_clock::now() + 1s;
        while (m_jobs->ResultSnapshot().resources.waitingForStorage == 0 && std::chrono::steady_clock::now() < deadline
        ) {
            std::this_thread::yield();
        }
        return m_jobs->ResultSnapshot().resources.waitingForStorage == 1;
    }
};

class PartialJobServiceTest final : public JobServiceTest
{
public:
    using Stage = SetupStage;
    void Prepare(Stage stage)
    {
        m_failSetupAfter = stage;
        SetUp();
    }
    void Cleanup() { TearDown(); }
    bool IsClean() const
    {
        return !m_jobs && !m_db && !m_workers && !m_coordinator && !m_service && !std::filesystem::exists(m_directory);
    }

private:
    void TestBody() override {}
};
TEST(JobServiceTestSetupTest, EveryConstructedPrefixCanFailAndReleaseItsRealResources)
{
    using Stage = PartialJobServiceTest::Stage;
    for (const auto stage :
         {Stage::kRegistry, Stage::kProjection, Stage::kWorkers, Stage::kCoordinator, Stage::kRunning}) {
        SCOPED_TRACE(static_cast<int>(stage));
        PartialJobServiceTest fixture;
        test::ScopeExit cleanup([&] { fixture.Cleanup(); });
        ::testing::TestPartResultArray failures;
        {
            ::testing::ScopedFakeTestPartResultReporter reporter(
                ::testing::ScopedFakeTestPartResultReporter::INTERCEPT_ONLY_CURRENT_THREAD, &failures
            );
            fixture.Prepare(stage);
        }
        ASSERT_EQ(failures.size(), 1);
        EXPECT_TRUE(failures.GetTestPartResult(0).fatally_failed());
        EXPECT_NE(std::string(failures.GetTestPartResult(0).message()).find("故意中断夹具装配"), std::string::npos);
        cleanup.Run();
        EXPECT_TRUE(fixture.IsClean());
    }
}

TEST_F(JobServiceTest, InvokeRootOwnsOpaqueInputAndReleasesCallerCapacityBeforeWaiting)
{
    const std::string bytes(
        "\0\xff"
        "abc",
        5
    );
    auto request = RootRequest(bytes);
    std::atomic<int> transfers{0};
    std::promise<void> inputTransferred;
    auto transferred = inputTransferred.get_future();
    request.inputTransferred = [&] {
        ++transfers;
        inputTransferred.set_value();
    };
    auto invoked = std::async(std::launch::async, [this, request = std::move(request)]() mutable {
        return m_service->InvokeRoot(std::move(request));
    });
    auto call = WaitCall();
    ASSERT_EQ(transferred.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(transfers.load(), 1);
    EXPECT_EQ(invoked.wait_for(0ms), std::future_status::timeout);
    EXPECT_EQ(test::PayloadBytes(call.invocation.input), bytes);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    EXPECT_TRUE(IsValidUuid(call.invocation.assignment.requestId));
    Finish(call, test::MakeJobResult(bytes));

    auto result = invoked.get();
    ASSERT_TRUE(std::holds_alternative<RootInvocationSuccess>(result));
    auto& success = std::get<RootInvocationSuccess>(result);
    EXPECT_EQ(success.job.State(), JobState::kSucceeded);
    EXPECT_EQ(success.job.jobId, call.invocation.assignment.binding.taskId);
    ASSERT_TRUE(success.job.Result());
    EXPECT_EQ(success.job.Result()->encoding, PayloadEncoding::kProtobuf);
    EXPECT_TRUE(success.result.IsMemory());
    EXPECT_EQ(success.result.MemoryBytes(), bytes);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    success.result.Release();
    EXPECT_EQ(m_calls.load(), 1);
}

TEST_F(JobServiceTest, ReceiverFailureKeepsItsPreciseCodeAndExecutionFactAfterTransportCompletion)
{
    std::vector<std::string> retained;
    // 本夹具没有冷缓存；四份未领取结果耗尽热席位，下一次接收工厂必须精确冻结失败。
    for (int index = 0; index < 4; ++index) {
        const auto started = Submit();
        ASSERT_EQ(started.code, JobStartCode::kOk);
        auto call = WaitCall();
        Finish(call, test::MakeJobResult("retained"));
        EXPECT_EQ(WaitState(started.jobId, JobState::kSucceeded).State(), JobState::kSucceeded);
        retained.push_back(started.jobId);
    }
    auto invoked = std::async(std::launch::async, [this] { return m_service->InvokeRoot(RootRequest()); });
    auto call = WaitCall();
    Finish(call, test::MakeJobResult("rejected"));
    ASSERT_EQ(invoked.wait_for(500ms), std::future_status::ready);
    auto result = invoked.get();
    ASSERT_TRUE(std::holds_alternative<RootInvocationFailure>(result));
    const auto& failure = std::get<RootInvocationFailure>(result);
    if (!failure.job) {
        FAIL() << "根调用失败未保留本代 Job";
    }
    ASSERT_TRUE(failure.job->Failure());
    EXPECT_EQ(failure.job->Failure()->execution.code, ExecutionCode::kUnavailable);
    EXPECT_EQ(failure.job->Failure()->execution.fact, execution_contract::ExecutionFact::kMayContinue);
    EXPECT_NE(failure.job->Failure()->message.find("未装配冷缓存"), std::string::npos);
    EXPECT_EQ(m_jobs->ResultSnapshot().resources.hotEntries, 4U);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 4U);
    EXPECT_EQ(m_coordinator->Snapshot().rootTrees, 0U);
    for (const auto& jobId : retained) {
        m_jobs->ReleaseResult(jobId);
    }
    EXPECT_EQ(m_jobs->ResultSnapshot().resources.hotBytes, 0U);
}

TEST_F(ColdResultJobServiceTest, StorageWaitKeepsTheOriginalDeadlineAndTimeoutSurvivesGenericCompletion)
{
    auto request = RootRequest("input", 500ms);
    const auto deadline = request.deadline;
    auto invoked = std::async(std::launch::async, [this, request = std::move(request)]() mutable {
        return m_service->InvokeRoot(std::move(request));
    });
    auto call = WaitCall();
    auto receiving = std::async(std::launch::async, [&] { Finish(call, test::MakeJobResult("body")); });
    ASSERT_TRUE(WaitForStorage());
    ASSERT_EQ(receiving.wait_for(1s), std::future_status::ready);
    receiving.get();
    ASSERT_EQ(invoked.wait_for(500ms), std::future_status::ready);
    auto outcome = invoked.get();
    ASSERT_TRUE(std::holds_alternative<RootInvocationFailure>(outcome));
    const auto& failure = std::get<RootInvocationFailure>(outcome);
    if (!failure.job) {
        FAIL() << "根调用失败未保留本代 Job";
    }
    ASSERT_TRUE(failure.job->Failure());
    EXPECT_EQ(failure.code, RootInvocationFailureCode::kExecution);
    EXPECT_EQ(failure.job->deadline, deadline);
    EXPECT_EQ(failure.job->State(), JobState::kTimedOut);
    EXPECT_EQ(failure.job->Failure()->execution.code, ExecutionCode::kTimeout);
    EXPECT_TRUE(failure.job->ExecutionMayContinue());
    // NativeTaskTestSupport 已把工厂失败泛化为 kInternal 并调用 done；它不能覆盖先冻结的 Timeout。
    EXPECT_FALSE(m_jobs->CompleteTask(
        failure.job->jobId, TaskOutcome::Failed(ExecutionCode::kTransportFailure, "迟到的传输失败"),
        failure.job->resultToken
    ));
    const auto retained = m_service->GetJob(failure.job->jobId);
    if (!retained) {
        FAIL() << "已冻结的 Job 未保留";
    }
    EXPECT_EQ(retained->Failure()->execution.code, ExecutionCode::kTimeout);
    EXPECT_EQ(m_jobs->ResultSnapshot().resources.waitingForStorage, 0U);
    EXPECT_EQ(m_jobs->ResultSnapshot().resources.hotBytes, 0U);
    EXPECT_EQ(m_coordinator->Snapshot().rootTrees, 0U);
    EXPECT_EQ(m_calls.load(), 1);
}

TEST_F(ColdResultJobServiceTest, CancellingColdWaitPreservesCancellationAfterTheGenericTransportTail)
{
    auto invoked = std::async(std::launch::async, [this] { return m_service->InvokeRoot(RootRequest()); });
    auto call = WaitCall();
    const auto jobId = call.invocation.assignment.binding.rootTaskId;
    auto receiving = std::async(std::launch::async, [&] { Finish(call, test::MakeJobResult("body")); });
    ASSERT_TRUE(WaitForStorage());
    const auto cancelled = m_service->CancelJob(jobId);
    if (!cancelled) {
        FAIL() << "冷容量等待中的 Job 未能取消";
    }
    EXPECT_EQ(cancelled->State(), JobState::kCancelled);
    ASSERT_EQ(receiving.wait_for(500ms), std::future_status::ready);
    receiving.get();
    ASSERT_EQ(invoked.wait_for(500ms), std::future_status::ready);
    auto outcome = invoked.get();
    ASSERT_TRUE(std::holds_alternative<RootInvocationFailure>(outcome));
    const auto& failure = std::get<RootInvocationFailure>(outcome);
    if (!failure.job) {
        FAIL() << "根调用失败未保留本代 Job";
    }
    ASSERT_TRUE(failure.job->Failure());
    EXPECT_EQ(failure.job->Failure()->execution.code, ExecutionCode::kCancelled);
    EXPECT_TRUE(failure.job->ExecutionMayContinue());
    const auto retained = m_service->GetJob(jobId);
    if (!retained) {
        FAIL() << "已冻结的 Job 未保留";
    }
    EXPECT_EQ(retained->Failure()->execution.code, ExecutionCode::kCancelled);
    EXPECT_EQ(m_jobs->ResultSnapshot().resources.waitingForStorage, 0U);
    EXPECT_EQ(m_coordinator->Snapshot().rootTrees, 0U);
    EXPECT_EQ(m_calls.load(), 1);
}

TEST_F(ColdResultJobServiceTest, ClosingServiceFreezesStoppingBeforeTheGenericTransportTail)
{
    auto invoked = std::async(std::launch::async, [this] { return m_service->InvokeRoot(RootRequest()); });
    auto call = WaitCall();
    const auto jobId = call.invocation.assignment.binding.rootTaskId;
    auto receiving = std::async(std::launch::async, [&] { Finish(call, test::MakeJobResult("body")); });
    ASSERT_TRUE(WaitForStorage());
    m_service->Close();
    ASSERT_EQ(receiving.wait_for(500ms), std::future_status::ready);
    receiving.get();
    ASSERT_EQ(invoked.wait_for(500ms), std::future_status::ready);
    auto outcome = invoked.get();
    ASSERT_TRUE(std::holds_alternative<RootInvocationFailure>(outcome));
    const auto& failure = std::get<RootInvocationFailure>(outcome);
    if (!failure.job) {
        FAIL() << "根调用失败未保留本代 Job";
    }
    ASSERT_TRUE(failure.job->Failure());
    EXPECT_EQ(failure.job->Failure()->execution.code, ExecutionCode::kStopping);
    EXPECT_TRUE(failure.job->ExecutionMayContinue());
    const auto retained = m_service->GetJob(jobId);
    if (!retained) {
        FAIL() << "已冻结的 Job 未保留";
    }
    EXPECT_EQ(retained->Failure()->execution.code, ExecutionCode::kStopping);
    EXPECT_EQ(m_jobs->ResultSnapshot().resources.waitingForStorage, 0U);
    EXPECT_EQ(m_coordinator->Snapshot().rootTrees, 0U);
    EXPECT_EQ(m_calls.load(), 1);
}

TEST_F(JobServiceTest, CompleteResultCallbackExceptionEndsTheWaitAndReleasesTheBodyWithoutRetry)
{
    auto request = RootRequest();
    auto invoked = std::async(std::launch::async, [this, request = std::move(request)]() mutable {
        return m_service->InvokeRoot(std::move(request));
    });
    auto call = WaitCall();
    m_failNextCompletionClock.store(true);
    Finish(call, test::MakeJobResult("complete"));
    ASSERT_EQ(invoked.wait_for(500ms), std::future_status::ready);
    auto result = invoked.get();
    ASSERT_TRUE(std::holds_alternative<RootInvocationFailure>(result));
    const auto& failure = std::get<RootInvocationFailure>(result);
    EXPECT_EQ(failure.code, RootInvocationFailureCode::kExecution);
    if (!failure.job) {
        FAIL() << "根调用失败未保留已接纳的 Job";
    }
    EXPECT_EQ(failure.job->State(), JobState::kFailed);
    ASSERT_TRUE(failure.job->Failure());
    EXPECT_EQ(failure.job->Failure()->execution.code, ExecutionCode::kInternal);
    EXPECT_EQ(failure.job->Failure()->message, "完整结果交接发生异常");
    EXPECT_FALSE(failure.job->Result());
    EXPECT_FALSE(m_failNextCompletionClock.load());
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    EXPECT_EQ(m_jobs->ResultSnapshot().size, 0U);
    EXPECT_EQ(m_coordinator->Snapshot().rootTrees, 0U);
    EXPECT_EQ(m_calls.load(), 1);
}
TEST_F(JobServiceTest, InvokeRootRejectsUnknownEncodingAndAmbiguousOrUnsupportedContractsBeforeAdmission)
{
    auto unknown = RootRequest();
    unknown.pluginId = "missing.plugin";
    auto result = m_service->InvokeRoot(std::move(unknown));
    ASSERT_TRUE(std::holds_alternative<RootInvocationFailure>(result));
    EXPECT_EQ(std::get<RootInvocationFailure>(result).code, RootInvocationFailureCode::kNotFound);
    EXPECT_FALSE(std::get<RootInvocationFailure>(result).job);

    auto mismatch = RootRequest();
    mismatch.inputEncoding = PayloadEncoding::kJson;
    result = m_service->InvokeRoot(std::move(mismatch));
    ASSERT_TRUE(std::holds_alternative<RootInvocationFailure>(result));
    EXPECT_EQ(std::get<RootInvocationFailure>(result).code, RootInvocationFailureCode::kEncodingMismatch);

    auto descriptor = test::MakeJobDescriptor();
    descriptor.contract.release.version = "2.0";
    descriptor.contract.operations.push_back({"binary.other", PayloadEncoding::kProtobuf, PayloadEncoding::kProtobuf});
    Report({descriptor});
    result = m_service->InvokeRoot(RootRequest());
    ASSERT_TRUE(std::holds_alternative<RootInvocationFailure>(result));
    EXPECT_EQ(std::get<RootInvocationFailure>(result).code, RootInvocationFailureCode::kInvalidArgument);

    descriptor = test::MakeJobDescriptor();
    descriptor.contract.release.version = "3.0";
    descriptor.publishedLimits.maxInputBytes = 1;
    Report({descriptor});
    result = m_service->InvokeRoot(RootRequest());
    ASSERT_TRUE(std::holds_alternative<RootInvocationFailure>(result));
    EXPECT_EQ(std::get<RootInvocationFailure>(result).code, RootInvocationFailureCode::kUnavailable);
    EXPECT_EQ(m_service->JobCount(), 0U);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    EXPECT_EQ(m_coordinator->Snapshot().rootTrees, 0U);
    EXPECT_EQ(m_calls.load(), 0);
}

TEST_F(JobServiceTest, InvokeRootDistinguishesPreAdmissionStopAndRejectedInputOwnership)
{
    std::atomic<int> transfers{0};
    auto stopped = RootRequest();
    stopped.stopRequested = [] { return true; };
    stopped.inputTransferred = [&] { ++transfers; };
    auto result = m_service->InvokeRoot(std::move(stopped));
    ASSERT_TRUE(std::holds_alternative<RootInvocationFailure>(result));
    EXPECT_EQ(std::get<RootInvocationFailure>(result).code, RootInvocationFailureCode::kCancelled);
    EXPECT_FALSE(std::get<RootInvocationFailure>(result).job);
    EXPECT_EQ(transfers.load(), 0);

    auto expired = RootRequest("input", 0ms);
    expired.inputTransferred = [&] { ++transfers; };
    result = m_service->InvokeRoot(std::move(expired));
    ASSERT_TRUE(std::holds_alternative<RootInvocationFailure>(result));
    EXPECT_EQ(std::get<RootInvocationFailure>(result).code, RootInvocationFailureCode::kInvalidArgument);
    EXPECT_EQ(transfers.load(), 1);
    EXPECT_EQ(m_service->JobCount(), 0U);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    EXPECT_EQ(m_calls.load(), 0);
}

TEST_F(JobServiceTest, InvokeRootCancellationReturnsBusinessFailureBeforeActualExecutionDrain)
{
    std::atomic<bool> stop{false};
    auto request = RootRequest();
    request.stopRequested = [&] { return stop.load(); };
    auto invoked = std::async(std::launch::async, [this, request = std::move(request)]() mutable {
        return m_service->InvokeRoot(std::move(request));
    });
    auto call = WaitCall();
    stop.store(true);
    auto result = invoked.get();
    ASSERT_TRUE(std::holds_alternative<RootInvocationFailure>(result));
    const auto& failure = std::get<RootInvocationFailure>(result);
    EXPECT_EQ(failure.code, RootInvocationFailureCode::kExecution);
    if (!failure.job) {
        FAIL() << "根调用失败未保留已接纳的 Job";
    }
    EXPECT_EQ(failure.job->State(), JobState::kCancelled);
    EXPECT_TRUE(failure.job->ExecutionMayContinue());
    EXPECT_EQ(m_coordinator->Snapshot().activeCalls, 1U);
    EXPECT_EQ(m_coordinator->Snapshot().awaitingExecutionExit, 1U);
    EXPECT_EQ(m_calls.load(), 1);
    Finish(call, ExecutionOutcome::Failed(ExecutionCode::kCancelled, "执行实际退出", {}, std::nullopt, true));
    EXPECT_EQ(m_coordinator->Snapshot().rootTrees, 0U);
}

TEST_F(JobServiceTest, InvokeRootDeadlineCancelsWithoutRetryOrPrematurelyReleasingExecution)
{
    auto request = RootRequest("input", 200ms);
    auto invoked = std::async(std::launch::async, [this, request = std::move(request)]() mutable {
        return m_service->InvokeRoot(std::move(request));
    });
    auto call = WaitCall();
    auto result = invoked.get();
    ASSERT_TRUE(std::holds_alternative<RootInvocationFailure>(result));
    const auto& failure = std::get<RootInvocationFailure>(result);
    if (!failure.job) {
        FAIL() << "根调用失败未保留已接纳的 Job";
    }
    EXPECT_EQ(failure.job->State(), JobState::kTimedOut);
    EXPECT_TRUE(failure.job->ExecutionMayContinue());
    EXPECT_EQ(m_coordinator->Snapshot().awaitingExecutionExit, 1U);
    EXPECT_EQ(m_calls.load(), 1);
    Finish(call, ExecutionOutcome::Failed(ExecutionCode::kTimeout, "执行实际退出", {}, std::nullopt, true));
    EXPECT_EQ(m_coordinator->Snapshot().rootTrees, 0U);
}

TEST_F(JobServiceTest, InvokeRootAlreadyPublishedSuccessWinsStopObservationWithoutHoldingRegistryLock)
{
    std::atomic<int> checks{0};
    std::promise<void> waiting;
    auto reachedWait = waiting.get_future();
    std::promise<void> resume;
    auto released = resume.get_future().share();
    auto request = RootRequest();
    request.stopRequested = [&] {
        const auto check = ++checks;
        if (check == 1) {
            return false;
        }
        if (check == 2) {
            waiting.set_value();
        }
        released.wait();
        return true;
    };
    auto invoked = std::async(std::launch::async, [this, request = std::move(request)]() mutable {
        return m_service->InvokeRoot(std::move(request));
    });
    test::ScopeExit resumeWait([&] { resume.set_value(); });
    auto call = WaitCall();
    ASSERT_EQ(reachedWait.wait_for(3s), std::future_status::ready);
    const auto id = call.invocation.assignment.binding.taskId;
    Finish(call, test::MakeJobResult());
    EXPECT_EQ(WaitState(id, JobState::kSucceeded).State(), JobState::kSucceeded);
    resumeWait.Run();
    auto result = invoked.get();
    ASSERT_TRUE(std::holds_alternative<RootInvocationSuccess>(result));
    EXPECT_EQ(std::get<RootInvocationSuccess>(result).job.jobId, id);
}

TEST_F(JobServiceTest, InvokeRootInputOwnershipCallbackFailureCancelsAcceptedRoot)
{
    auto request = RootRequest();
    request.inputTransferred = [] { throw std::runtime_error("调用方输入预算通知失败"); };
    auto result = m_service->InvokeRoot(std::move(request));
    ASSERT_TRUE(std::holds_alternative<RootInvocationFailure>(result));
    const auto& failure = std::get<RootInvocationFailure>(result);
    EXPECT_EQ(failure.code, RootInvocationFailureCode::kInternal);
    if (!failure.job) {
        FAIL() << "根调用失败未保留已接纳的 Job";
    }
    EXPECT_EQ(failure.job->State(), JobState::kCancelled);
    ASSERT_TRUE(failure.job->Failure());
    EXPECT_EQ(failure.job->Failure()->execution.code, ExecutionCode::kCancelled);
    EXPECT_EQ(failure.message, "根调用处理失败");
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
}

TEST_F(JobServiceTest, PreservesOwnedInputUntilTheResultArrives)
{
    const std::string bytes(
        "\0\xff"
        "abc",
        5
    );
    const auto accepted = Submit(bytes);
    ASSERT_EQ(accepted.code, JobStartCode::kOk);
    auto call = WaitCall();
    EXPECT_EQ(test::PayloadBytes(call.invocation.input), bytes);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    EXPECT_EQ(std::get<JobResultFailure>(m_service->GetResult(accepted.jobId)).code, JobResultCode::kNotReady);
    Finish(call, test::MakeJobResult(bytes));
    const auto record = WaitState(accepted.jobId, JobState::kSucceeded);
    ASSERT_TRUE(record.Result());
    EXPECT_EQ(m_jobs->ResultSnapshot().size, bytes.size());
    auto result = m_service->GetResult(accepted.jobId);
    ASSERT_TRUE(std::holds_alternative<JobResult>(result));
    auto& body = std::get<JobResult>(result);
    EXPECT_EQ(body.MemoryBytes(), bytes);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    body.Release();
}

TEST_F(JobServiceTest, JobObservationLeavesTaskProgressAndJobLifecycleIndependent)
{
    const auto started = Submit();
    ASSERT_EQ(started.code, JobStartCode::kOk);
    auto call = WaitCall();
    const auto taskId = call.invocation.assignment.binding.taskId;
    ASSERT_TRUE(m_coordinator->ReportExecutionState(
        {taskId,
         execution_contract::ExecutionPhase::kAccepted,
         {},
         {},
         execution_contract::ExecutionProgress{"Calculating", 2, 3, 7}},
        m_session.instanceId
    ));
    const JobService& queries = *m_service;
    for (int query = 0; query < 2; ++query) {
        const auto job = queries.GetJob(started.jobId);
        if (!job) {
            FAIL() << "查询未返回已接纳的 Job";
        }
        EXPECT_EQ(job->State(), JobState::kRunning);
        EXPECT_FALSE(job->Result());
        EXPECT_FALSE(job->Failure());
        const auto progress = m_coordinator->RootProgress(taskId);
        if (!progress) {
            FAIL() << "运行中的根任务未保留执行进度";
        }
        EXPECT_EQ(progress->stage, "Calculating");
        EXPECT_EQ(progress->completed, 2U);
        EXPECT_EQ(progress->revision, 7U);
    }
    Finish(call, test::MakeJobResult());
    const auto completed = WaitState(started.jobId, JobState::kSucceeded);
    EXPECT_TRUE(completed.Result());
    EXPECT_FALSE(completed.Failure());
}
TEST_F(JobServiceTest, BusyBackendKeepsJobPendingUntilActualCapacityReturns)
{
    const auto first = Submit();
    ASSERT_EQ(first.code, JobStartCode::kOk);
    auto running = WaitCall();
    const auto second = Submit("second");
    ASSERT_EQ(second.code, JobStartCode::kOk);
    EXPECT_EQ(WaitState(second.jobId, JobState::kPending).State(), JobState::kPending);
    EXPECT_EQ(m_calls.load(), 1);
    Finish(running, test::MakeJobResult());
    auto next = WaitCall();
    EXPECT_EQ(test::PayloadBytes(next.invocation.input), "second");
    Finish(next, test::MakeJobResult());
    EXPECT_EQ(WaitState(second.jobId, JobState::kSucceeded).State(), JobState::kSucceeded);
    EXPECT_EQ(m_calls.load(), 2);
}

TEST_F(JobServiceTest, PendingTimeoutReleasesQueuedInputWithoutDispatch)
{
    const auto first = Submit();
    ASSERT_EQ(first.code, JobStartCode::kOk);
    auto running = WaitCall();
    const auto expired = Submit("expires", 30ms);
    ASSERT_EQ(expired.code, JobStartCode::kOk);
    const auto timedOut = WaitState(expired.jobId, JobState::kTimedOut);
    EXPECT_FALSE(timedOut.ExecutionMayContinue());
    // 等待排队输入实际释放，运行中输入仍由执行端持有。

    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    // 过期项释放排队输入，后续任务仍可接纳并使用返回的执行容量。
    const auto replacement = Submit("replacement");
    ASSERT_EQ(replacement.code, JobStartCode::kOk);
    Finish(running, test::MakeJobResult());
    auto next = WaitCall();
    EXPECT_EQ(test::PayloadBytes(next.invocation.input), "replacement");
    Finish(next, test::MakeJobResult());
    EXPECT_EQ(WaitState(expired.jobId, JobState::kTimedOut).State(), JobState::kTimedOut);
    EXPECT_EQ(WaitState(replacement.jobId, JobState::kSucceeded).State(), JobState::kSucceeded);
    EXPECT_EQ(m_calls.load(), 2);
}

TEST_F(JobServiceTest, PendingCancellationReleasesQueueWithoutCancellingOtherJobs)
{
    const auto first = Submit();
    ASSERT_EQ(first.code, JobStartCode::kOk);
    auto running = WaitCall();
    const auto second = Submit("cancelled");
    ASSERT_EQ(second.code, JobStartCode::kOk);
    const auto cancelled = m_service->CancelJob(second.jobId);
    if (!cancelled) {
        FAIL() << "取消已排队的 Job 未返回状态";
    }
    EXPECT_FALSE(cancelled->ExecutionMayContinue());
    const auto replacement = Submit("replacement");
    ASSERT_EQ(replacement.code, JobStartCode::kOk);
    Finish(running, test::MakeJobResult());
    auto next = WaitCall();
    EXPECT_EQ(test::PayloadBytes(next.invocation.input), "replacement");
    Finish(next, test::MakeJobResult());
    EXPECT_EQ(WaitState(replacement.jobId, JobState::kSucceeded).State(), JobState::kSucceeded);
    EXPECT_EQ(m_calls.load(), 2);
}

TEST_F(JobServiceTest, CapacityChangeAfterPreparationRollsBackJobAdmission)
{
    const auto preparedCall = test::MakeJobInvocation(std::string(32, 'i'));
    auto prepared = test::PrepareRootCall(*m_workers, preparedCall, JobTimePoint::clock::now() + 1s);
    auto inputSmall = test::MakeJobDescriptor();
    inputSmall.publishedLimits.maxInputBytes = 16;
    Report({inputSmall});
    EXPECT_EQ(m_service->StartJob(std::move(prepared)).code, JobStartCode::kUnavailable);
    EXPECT_EQ(m_calls.load(), 0);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
}
TEST_F(JobServiceTest, SmallerFixedResultConfigurationDoesNotRejectPreparedRoot)
{
    const auto input = test::MakeJobInvocation(std::string(32, 'i'));
    auto prepared = test::PrepareRootCall(*m_workers, input, JobTimePoint::clock::now() + 1s);
    auto smallerResult = test::MakeJobDescriptor();
    smallerResult.publishedLimits.maxResultBytes = 16;
    Report({smallerResult});
    const auto started = m_service->StartJob(std::move(prepared));
    ASSERT_EQ(started.code, JobStartCode::kOk);
    auto call = WaitCall();
    Finish(call, test::MakeJobResult());
    EXPECT_EQ(WaitState(started.jobId, JobState::kSucceeded).State(), JobState::kSucceeded);
    EXPECT_EQ(m_calls.load(), 1);
}

TEST_F(JobServiceTest, FullQueueRollsBackAdmissionAndCloseCancelsOnlyQueuedWork)
{
    const auto first = Submit();
    ASSERT_EQ(first.code, JobStartCode::kOk);
    auto call = WaitCall();
    std::vector<std::string> queued;
    bool full = false;
    for (std::size_t index = 0; index < 5; ++index) {
        const auto next = Submit();
        if (next.code == JobStartCode::kUnavailable) {
            full = true;
            break;
        }
        ASSERT_EQ(next.code, JobStartCode::kOk);
        queued.push_back(next.jobId);
    }
    ASSERT_TRUE(full);
    ASSERT_FALSE(queued.empty());
    EXPECT_EQ(m_jobs->JobCount(), queued.size() + 1);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    m_service->Close();
    for (const auto& id : queued) {
        const auto record = WaitState(id, JobState::kFailed);
        ASSERT_TRUE(record.Failure());
        EXPECT_EQ(record.Failure()->execution.code, ExecutionCode::kStopping);
        EXPECT_EQ(record.Failure()->execution.fact, execution_contract::ExecutionFact::kNotStarted);
        EXPECT_FALSE(record.ExecutionMayContinue());
    }

    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    auto stopped = std::async(std::launch::async, [this] { m_service->Stop(); });
    EXPECT_EQ(stopped.wait_for(20ms), std::future_status::timeout);
    Finish(call, test::MakeJobResult());
    stopped.get();
    EXPECT_EQ(WaitState(first.jobId, JobState::kSucceeded).State(), JobState::kSucceeded);
    EXPECT_EQ(m_calls.load(), 1);
}
TEST_F(JobServiceTest, RunningDeadlineDoesNotAssumeAlgorithmStoppedAndLateSuccessCannotOverwrite)
{
    const auto accepted = Submit("input", 30ms);
    ASSERT_EQ(accepted.code, JobStartCode::kOk);
    auto call = WaitCall();
    const auto record = WaitState(accepted.jobId, JobState::kTimedOut);
    EXPECT_TRUE(record.ExecutionMayContinue());

    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    auto stopped = std::async(std::launch::async, [this] { m_service->Stop(); });
    EXPECT_EQ(stopped.wait_for(20ms), std::future_status::timeout);
    Finish(call, test::MakeJobResult());
    stopped.get();
    EXPECT_EQ(WaitState(accepted.jobId, JobState::kTimedOut).State(), JobState::kTimedOut);
    EXPECT_EQ(m_calls.load(), 1);
}
TEST_F(JobServiceTest, TransportFailureIsNotRetriedAndCarriesUncertainExecution)
{
    const auto accepted = Submit();
    ASSERT_EQ(accepted.code, JobStartCode::kOk);
    auto call = WaitCall();
    Finish(
        call, ExecutionOutcome::Failed(ExecutionCode::kTransportFailure, "连接中断", "有限诊断", std::nullopt, true)
    );
    const auto record = WaitState(accepted.jobId, JobState::kFailed);
    EXPECT_EQ(record.Failure()->execution.code, ExecutionCode::kTransportFailure);
    EXPECT_EQ(record.Failure()->execution.diagnostics, "有限诊断");
    EXPECT_TRUE(record.ExecutionMayContinue());
    EXPECT_FALSE(m_workers->HasNode(m_session.endpoint));
    EXPECT_EQ(m_calls.load(), 1);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
}
TEST_F(JobServiceTest, FatalAssertionReleasesTheOwnedCallAndAllowsTheServiceToStop)
{
    const auto accepted = Submit();
    ASSERT_EQ(accepted.code, JobStartCode::kOk);
    ::testing::TestPartResultArray failures;
    {
        ::testing::ScopedFakeTestPartResultReporter reporter(
            ::testing::ScopedFakeTestPartResultReporter::INTERCEPT_ONLY_CURRENT_THREAD, &failures
        );
        AbortWhileCallOwned();
    }
    ASSERT_EQ(failures.size(), 1);
    EXPECT_TRUE(failures.GetTestPartResult(0).fatally_failed());
    EXPECT_NE(std::string(failures.GetTestPartResult(0).message()).find("故意中断持有派发的测试"), std::string::npos);
    const auto rejected = WaitState(accepted.jobId, JobState::kFailed);
    EXPECT_EQ(rejected.Failure()->execution.code, ExecutionCode::kStopping);
    EXPECT_FALSE(rejected.ExecutionMayContinue());

    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    auto stopped = std::async(std::launch::async, [this] { m_service->Stop(); });
    test::RequireTestDrain(stopped.wait_for(2s) == std::future_status::ready, "断言失败后的 Job 服务");
    stopped.get();
    EXPECT_EQ(m_calls.load(), 1);
}
TEST_F(JobServiceTest, DuplicatePortCallbacksConvergeExactlyOnce)
{
    const auto accepted = Submit();
    ASSERT_EQ(accepted.code, JobStartCode::kOk);
    auto call = WaitCall();
    auto duplicate = call.done;
    Finish(call, test::MakeJobResult("first"));
    duplicate(ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "迟到失败"));
    duplicate = {};
    EXPECT_FALSE(WaitState(accepted.jobId, JobState::kSucceeded).Failure());
    EXPECT_EQ(m_jobs->ResultSnapshot().size, 5U);
    auto result = m_service->GetResult(accepted.jobId);
    ASSERT_TRUE(std::holds_alternative<JobResult>(result));
    auto& body = std::get<JobResult>(result);
    EXPECT_EQ(body.MemoryBytes(), "first");
    body.Release();
}
TEST_F(JobServiceTest, InvalidOrExpiredSubmissionDoesNotAllocateOrExecute)
{
    EXPECT_EQ(Submit(std::string(65, 'i')).code, JobStartCode::kInvalidArgument);
    EXPECT_EQ(Submit("input", 0ms).code, JobStartCode::kInvalidArgument);
    auto invocation = test::MakeJobInvocation();
    invocation.selected.selection.release.version += "+other";
    EXPECT_EQ(
        m_service->StartJob(test::PrepareRootCall(*m_workers, invocation, JobTimePoint::clock::now() + 1s)).code,
        JobStartCode::kNotFound
    );
    EXPECT_EQ(m_calls.load(), 0);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
}
}  // namespace
}  // namespace dcp

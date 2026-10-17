#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "contracts/PluginContract.h"
#include "infra/identity/Uuid.h"
#include "job/JobService.h"
#include "node/NodeService.h"
#include "projection/RuntimeDb.h"
#include "support/InvocationTestSupport.h"
#include "support/JobTestSupport.h"
#include "support/NativeTaskTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/RootCallTestSupport.h"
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
        NodeDispatchTarget target;
        BoundExecution invocation;
        ExecutionDone done;
    };
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-job-service-" + GenerateUuidV4());
        JobResultStoreOptions storeOptions;
        storeOptions.directory = m_directory / "results";
        storeOptions.maxTotalSize = 4096;
        storeOptions.maxFileSize = 1024;
        storeOptions.minFreeSize = 0;
        m_store = std::make_unique<JobResultStore>(storeOptions);
        JobRegistryOptions registryOptions;
        registryOptions.resultRetention = 1s;
        m_jobs = std::make_unique<JobRegistry>(registryOptions, *m_store);
        RuntimeDbOptions dbOptions;
        dbOptions.dbPath = m_directory / "runtime.db";
        m_db = std::make_unique<RuntimeDb>(dbOptions);
        ASSERT_EQ(m_db->Initialize(1), RuntimeDbInitResult::kReady);
        NodeServiceOptions workerOptions;
        workerOptions.heartbeatTimeout = 10s;
        m_workers = std::make_unique<NodeService>(workerOptions);
        ASSERT_TRUE(m_workers->RegisterNode(m_session.endpoint, m_session.instanceId, 4).accepted);
        Report({test::MakeJobDescriptor()});
        TaskExecutionPort port;
        port = [this](
                   NodeDispatchTarget target, BoundExecution invocation, TaskPayloadReceiverFactory receiver,
                   TaskDone done
               ) {
            ++m_calls;
            std::lock_guard<std::mutex> lock(m_mutex);
            const auto taskId = invocation.assignment.binding.taskId;
            auto completion = [this, taskId, done = std::move(done),
                               receiver = std::move(receiver)](ExecutionOutcome outcome) mutable {
                done(test::DeliverTaskResult(std::move(outcome), receiver));
                m_coordinator->ReportExecutionExited(taskId);
            };
            m_pending.push_back({std::move(target), std::move(invocation), std::move(completion)});
            m_condition.notify_all();
        };
        JobServiceOptions options;
        options.executor = {1, 1, 64};
        options.maxPayloadSize = 64;
        options.sweepInterval = 1ms;
        m_coordinator = std::make_unique<TaskCoordinator>(GenerateUuidV4(), *m_workers, std::move(port));
        m_service = std::make_unique<JobService>(*m_jobs, *m_coordinator, options);
        ASSERT_TRUE(m_service->Start());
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
                if (call.done) {
                    auto done = std::exchange(call.done, {});
                    done(ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "测试排空"));
                }
            }
            m_service->Stop();
        }
        m_service.reset();
        m_coordinator.reset();
        m_workers.reset();
        m_db.reset();
        m_jobs.reset();
        m_store.reset();
        std::filesystem::remove_all(m_directory);
    }
    void Report(std::vector<PluginDefinition> descriptors)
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
    JobRecord WaitState(const std::string& id, JobState state)
    {
        const auto limit = JobTimePoint::clock::now() + 3s;
        while (JobTimePoint::clock::now() < limit) {
            const auto record = m_service->GetJob(id);
            if (record && record->state == state) {
                return *record;
            }
            std::this_thread::sleep_for(1ms);
        }
        throw std::runtime_error("Job 未达到预期状态");
    }
    void Finish(Call& call, ExecutionOutcome outcome)
    {
        auto done = std::exchange(call.done, {});
        done(std::move(outcome));
    }
    const NodeSessionIdentity m_session{"127.0.0.1:1", "00000000-0000-4000-8000-000000000002"};
    std::filesystem::path m_directory;
    std::unique_ptr<JobResultStore> m_store;
    std::unique_ptr<JobRegistry> m_jobs;
    std::unique_ptr<RuntimeDb> m_db;
    std::unique_ptr<NodeService> m_workers;
    std::unique_ptr<TaskCoordinator> m_coordinator;
    std::unique_ptr<JobService> m_service;
    std::atomic<int> m_calls{0};
    std::mutex m_mutex;
    std::condition_variable m_condition;
    std::vector<Call> m_pending;
};
TEST_F(JobServiceTest, ReservesOutputBeforeDispatchAndPreservesOpaqueOwnedInput)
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
    EXPECT_EQ(call.target.descriptor.release.packageDigest, std::string(64, 'a'));
    EXPECT_EQ(m_store->UsedSize(), 32U);
    EXPECT_EQ(std::get<JobResultFailure>(m_service->GetResult(accepted.jobId)).code, JobResultCode::kNotReady);
    Finish(call, test::MakeJobResult(bytes));
    const auto record = WaitState(accepted.jobId, JobState::kSucceeded);
    EXPECT_EQ(record.resultRetention, 1s);
    EXPECT_EQ(m_store->UsedSize(), bytes.size());
    EXPECT_TRUE(std::holds_alternative<JobResultLease>(m_service->GetResult(accepted.jobId)));
}
TEST_F(JobServiceTest, CapacityChangeAfterPreparationRollsBackResultReservation)
{
    const auto preparedCall = test::MakeJobInvocation(std::string(32, 'i'));
    auto prepared = test::PrepareRootCall(*m_workers, preparedCall, JobTimePoint::clock::now() + 1s);
    auto inputSmall = test::MakeJobDescriptor();
    inputSmall.limits.maxInputSize = 16;
    auto outputSmall = test::MakeJobDescriptor();
    outputSmall.limits.maxResultSize = 16;
    Report({inputSmall, outputSmall});
    EXPECT_EQ(m_service->StartJob(std::move(prepared)).code, JobStartCode::kUnavailable);
    EXPECT_EQ(m_calls.load(), 0);
    EXPECT_EQ(m_store->EntryCount(), 0U);
}
TEST_F(JobServiceTest, FullQueueRollsBackNewReservationAndCloseCancelsOnlyQueuedWork)
{
    const auto first = Submit();
    ASSERT_EQ(first.code, JobStartCode::kOk);
    auto call = WaitCall();
    const auto second = Submit();
    ASSERT_EQ(second.code, JobStartCode::kOk);
    EXPECT_EQ(Submit().code, JobStartCode::kUnavailable);
    EXPECT_EQ(m_jobs->JobCount(), 2U);
    EXPECT_EQ(m_store->UsedSize(), 64U);
    m_service->Close();
    const auto queued = WaitState(second.jobId, JobState::kFailed);
    EXPECT_EQ(queued.failureStage, JobFailureStage::kShutdown);
    EXPECT_FALSE(queued.executionMayContinue);
    EXPECT_EQ(m_store->UsedSize(), 32U);
    auto stopped = std::async(std::launch::async, [this] { m_service->Stop(); });
    EXPECT_EQ(stopped.wait_for(20ms), std::future_status::timeout);
    Finish(call, test::MakeJobResult());
    stopped.get();
    EXPECT_EQ(WaitState(first.jobId, JobState::kSucceeded).state, JobState::kSucceeded);
    EXPECT_EQ(m_calls.load(), 1);
}
TEST_F(JobServiceTest, RunningDeadlineDoesNotAssumeAlgorithmStoppedAndLateSuccessCannotOverwrite)
{
    const auto accepted = Submit("input", 30ms);
    ASSERT_EQ(accepted.code, JobStartCode::kOk);
    auto call = WaitCall();
    const auto record = WaitState(accepted.jobId, JobState::kTimedOut);
    EXPECT_TRUE(record.executionMayContinue);
    EXPECT_EQ(m_store->UsedSize(), 0U);
    auto stopped = std::async(std::launch::async, [this] { m_service->Stop(); });
    EXPECT_EQ(stopped.wait_for(20ms), std::future_status::timeout);
    Finish(call, test::MakeJobResult());
    stopped.get();
    EXPECT_EQ(WaitState(accepted.jobId, JobState::kTimedOut).state, JobState::kTimedOut);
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
    EXPECT_EQ(record.executionCode, ExecutionCode::kTransportFailure);
    EXPECT_EQ(record.diagnostics, "有限诊断");
    EXPECT_TRUE(record.executionMayContinue);
    EXPECT_FALSE(m_workers->HasNode(m_session.endpoint));
    EXPECT_EQ(m_calls.load(), 1);
    EXPECT_EQ(m_store->UsedSize(), 0U);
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
    EXPECT_EQ(WaitState(accepted.jobId, JobState::kSucceeded).errorMessage, "");
    EXPECT_EQ(m_store->UsedSize(), 5U);
}
TEST_F(JobServiceTest, InvalidOrExpiredSubmissionDoesNotReserveOrExecute)
{
    EXPECT_EQ(Submit(std::string(65, 'i')).code, JobStartCode::kInvalidArgument);
    EXPECT_EQ(Submit("input", 0ms).code, JobStartCode::kInvalidArgument);
    auto invocation = test::MakeJobInvocation();
    invocation.selected.selection.release.packageDigest.assign(64, 'b');
    EXPECT_EQ(
        m_service->StartJob(test::PrepareRootCall(*m_workers, invocation, JobTimePoint::clock::now() + 1s)).code,
        JobStartCode::kNotFound
    );
    EXPECT_EQ(m_calls.load(), 0);
    EXPECT_EQ(m_store->UsedSize(), 0U);
}
}  // namespace
}  // namespace dcp

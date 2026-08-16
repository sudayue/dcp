#include <string>

#include <gtest/gtest.h>

#include "Job/JobRegistry.h"

namespace dcp {
namespace {

JobRecord MakePendingJob(const std::string& jobId, const std::string& endpoint = "worker-a",
                         const std::string& instanceId = "instance-a")
{
    JobRecord record;
    record.jobId = jobId;
    record.routeKey = "model/7";
    record.workerEndpoint = endpoint;
    record.workerInstanceId = instanceId;
    record.updatedAt = std::chrono::steady_clock::now();
    return record;
}

WorkerJobEvent MakeEvent(const std::string& jobId, std::uint64_t revision, JobState state,
                         std::uint32_t progressPercent)
{
    WorkerJobEvent event;
    event.endpoint = "worker-a";
    event.workerInstanceId = "instance-a";
    event.jobId = jobId;
    event.revision = revision;
    event.state = state;
    event.progressPercent = progressPercent;
    return event;
}

std::string MakeResult(const std::string& value)
{
    return R"({"value":")" + value + R"("})";
}

TEST(JobRegistryTest, CreatesFindsAndRejectsDuplicateJobs)
{
    JobRegistry registry;
    EXPECT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    EXPECT_FALSE(registry.CreatePendingJob(MakePendingJob("job-a")));

    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kPending, record->state);
    EXPECT_FALSE(registry.FindJob("missing").has_value());
}

TEST(JobRegistryTest, RejectsInvalidPendingJobRecords)
{
    JobRegistry registry;
    JobRecord record = MakePendingJob("job-a");

    record.routeKey.clear();
    EXPECT_FALSE(registry.CreatePendingJob(record));
    record = MakePendingJob("job-a");
    record.workerEndpoint.clear();
    EXPECT_FALSE(registry.CreatePendingJob(record));
    record = MakePendingJob("job-a");
    record.workerInstanceId.clear();
    EXPECT_FALSE(registry.CreatePendingJob(record));
    record = MakePendingJob("job-a");
    record.state = JobState::kRunning;
    EXPECT_FALSE(registry.CreatePendingJob(record));
    record = MakePendingJob("job-a");
    record.acceptedEventRevision = 1;
    EXPECT_FALSE(registry.CreatePendingJob(record));
    EXPECT_EQ(0U, registry.JobCount());
}

TEST(JobRegistryTest, RejectsMissingJobAndMismatchedWorkerWithoutMutation)
{
    JobRegistry registry;
    EXPECT_EQ(JobEventCode::kNotFound,
              registry.ApplyWorkerEvent(MakeEvent("missing", 1, JobState::kRunning, 10), true).code);
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));

    auto event = MakeEvent("job-a", 1, JobState::kRunning, 10);
    event.workerInstanceId = "instance-old";
    const JobEventApplyResult result = registry.ApplyWorkerEvent(event, true);

    EXPECT_EQ(JobEventCode::kInvalidArgument, result.code);
    EXPECT_EQ(0U, result.acceptedRevision);
    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kPending, record->state);
}

TEST(JobRegistryTest, HandlesDuplicateBeforeUnavailableWorker)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    ASSERT_EQ(JobEventCode::kOk, registry.ApplyWorkerEvent(MakeEvent("job-a", 5, JobState::kRunning, 20), true).code);

    const JobEventApplyResult duplicate =
        registry.ApplyWorkerEvent(MakeEvent("job-a", 5, JobState::kRunning, 20), false);

    EXPECT_EQ(JobEventCode::kAlreadyExists, duplicate.code);
    EXPECT_EQ(5U, duplicate.acceptedRevision);
    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kRunning, record->state);
    EXPECT_EQ(20U, record->progressPercent);
}

TEST(JobRegistryTest, PreservesTerminalJobBeforeUnavailableWorkerCheck)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    ASSERT_EQ(JobEventCode::kOk,
              registry.ApplyWorkerEvent(MakeEvent("job-a", 1, JobState::kSucceeded, 100), true).code);

    const JobEventApplyResult result = registry.ApplyWorkerEvent(MakeEvent("job-a", 2, JobState::kRunning, 50), false);

    EXPECT_EQ(JobEventCode::kAlreadyExists, result.code);
    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kSucceeded, record->state);
    EXPECT_EQ(1U, record->acceptedEventRevision);
}

TEST(JobRegistryTest, NewEventFromUnavailableWorkerFailsWithoutAdvancingRevision)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));

    const JobEventApplyResult result = registry.ApplyWorkerEvent(MakeEvent("job-a", 1, JobState::kRunning, 10), false);

    EXPECT_EQ(JobEventCode::kUnavailable, result.code);
    EXPECT_EQ(0U, result.acceptedRevision);
    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kFailed, record->state);
    EXPECT_EQ(100U, record->progressPercent);
    EXPECT_EQ(0U, record->acceptedEventRevision);
}

TEST(JobRegistryTest, RejectsInvalidTransitionAndProgressRegression)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    ASSERT_EQ(JobEventCode::kOk, registry.ApplyWorkerEvent(MakeEvent("job-a", 1, JobState::kRunning, 50), true).code);

    EXPECT_EQ(JobEventCode::kInvalidArgument,
              registry.ApplyWorkerEvent(MakeEvent("job-a", 2, JobState::kRunning, 49), true).code);
    EXPECT_EQ(JobEventCode::kInvalidArgument,
              registry.ApplyWorkerEvent(MakeEvent("job-a", 2, JobState::kRunning, 101), true).code);
    auto failedEvent = MakeEvent("job-a", 2, JobState::kFailed, 100);
    EXPECT_EQ(JobEventCode::kInvalidArgument, registry.ApplyWorkerEvent(failedEvent, true).code);
    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(1U, record->acceptedEventRevision);
    EXPECT_EQ(50U, record->progressPercent);
}

TEST(JobRegistryTest, AppliesOnlyFetchedValidRefreshWithoutAdvancingEventRevision)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    ASSERT_EQ(JobEventCode::kOk, registry.ApplyWorkerEvent(MakeEvent("job-a", 3, JobState::kRunning, 25), true).code);
    const WorkerDispatchTarget worker{"worker-a", "instance-a"};

    EXPECT_FALSE(registry.ApplyWorkerRefresh("job-a", worker, JobRefreshData{}));
    JobRefreshData refresh;
    refresh.fetched = true;
    refresh.state = JobState::kSucceeded;
    refresh.progressPercent = 100;
    refresh.resultJson = MakeResult("done");
    EXPECT_TRUE(registry.ApplyWorkerRefresh("job-a", worker, refresh));

    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kSucceeded, record->state);
    EXPECT_EQ(3U, record->acceptedEventRevision);
    EXPECT_EQ(MakeResult("done"), record->resultJson);
}

TEST(JobRegistryTest, WorkerRefreshAcceptsFailedStateWithoutErrorText)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    ASSERT_EQ(JobEventCode::kOk, registry.ApplyWorkerEvent(MakeEvent("job-a", 3, JobState::kRunning, 25), true).code);
    const WorkerDispatchTarget worker{"worker-a", "instance-a"};
    JobRefreshData refresh;
    refresh.fetched = true;
    refresh.state = JobState::kFailed;
    refresh.progressPercent = 100;

    EXPECT_TRUE(registry.ApplyWorkerRefresh("job-a", worker, refresh));

    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kFailed, record->state);
    EXPECT_TRUE(record->errorMessage.empty());
    EXPECT_EQ(3U, record->acceptedEventRevision);
}

TEST(JobRegistryTest, DispatchFailureDoesNotOverwriteTerminalEvent)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    ASSERT_EQ(JobEventCode::kOk,
              registry.ApplyWorkerEvent(MakeEvent("job-a", 1, JobState::kSucceeded, 100), true).code);

    EXPECT_FALSE(registry.ApplyDispatchFailure("job-a", "late dispatch failure"));
    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kSucceeded, record->state);
}

TEST(JobRegistryTest, FailsJobsForUnavailableWorkerSessionsInOneBatch)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a", "worker-a", "instance-a")));
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-b", "worker-a", "instance-a")));
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-c", "worker-b", "instance-b")));

    const WorkerSessionSet sessions = registry.ListActiveWorkerSessions();
    EXPECT_EQ(2U, sessions.size());
    const WorkerSessionSet unavailable{{"worker-a", "instance-a"}};
    EXPECT_EQ(2U, registry.FailJobsForWorkers(unavailable, "Worker expired"));

    EXPECT_EQ(JobState::kFailed, registry.FindJob("job-a")->state);
    EXPECT_EQ(JobState::kFailed, registry.FindJob("job-b")->state);
    EXPECT_EQ(JobState::kPending, registry.FindJob("job-c")->state);
    EXPECT_EQ(1U, registry.ListActiveJobs().size());
}

TEST(JobRegistryTest, TerminalTransitionSetsFinishedAtOnce)
{
    auto now = std::chrono::steady_clock::time_point{};
    JobRegistryOptions options;
    options.clockNow = [&now]() { return now; };
    JobRegistry registry(options);
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));

    ASSERT_EQ(JobEventCode::kOk,
              registry.ApplyWorkerEvent(MakeEvent("job-a", 1, JobState::kSucceeded, 100), true).code);
    const auto firstFinishedAt = registry.FindJob("job-a")->finishedAt;
    now += std::chrono::hours(1);
    EXPECT_FALSE(registry.ApplyDispatchFailure("job-a", "迟到的失败"));

    ASSERT_TRUE(firstFinishedAt.has_value());
    EXPECT_EQ(firstFinishedAt, registry.FindJob("job-a")->finishedAt);
}

TEST(JobRegistryTest, CleanupExpiresOldestTerminalJobsFirstAndReturnsNotFound)
{
    auto now = std::chrono::steady_clock::time_point{};
    JobRegistryOptions options;
    options.terminalRetention = std::chrono::seconds(10);
    options.clockNow = [&now]() { return now; };
    JobRegistry registry(options);
    ASSERT_TRUE(registry.CreateFailedJob("job-old", "model/7", "失败"));
    now += std::chrono::seconds(5);
    ASSERT_TRUE(registry.CreateFailedJob("job-new", "model/7", "失败"));
    now += std::chrono::seconds(6);

    EXPECT_EQ(1U, registry.CleanupTerminalJobs());
    EXPECT_FALSE(registry.FindJob("job-old").has_value());
    EXPECT_TRUE(registry.FindJob("job-new").has_value());
}

TEST(JobRegistryTest, CleanupHonorsBatchSizeAndNeverEvictsActiveJob)
{
    JobRegistryOptions options;
    options.maxTerminalJobs = 0;
    options.cleanupBatchSize = 1;
    JobRegistry registry(options);
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-active")));
    ASSERT_TRUE(registry.CreateFailedJob("job-a", "model/7", "失败"));
    ASSERT_TRUE(registry.CreateFailedJob("job-b", "model/7", "失败"));

    EXPECT_EQ(1U, registry.CleanupTerminalJobs());
    EXPECT_EQ(2U, registry.JobCount());
    EXPECT_TRUE(registry.FindJob("job-active").has_value());
}

TEST(JobRegistryTest, OversizedResultFailsJobWithoutStoringPayload)
{
    JobRegistryOptions options;
    options.maxResultBytesPerJob = 8;
    JobRegistry registry(options);
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    auto event = MakeEvent("job-a", 1, JobState::kSucceeded, 100);
    event.resultJson = MakeResult(std::string(64, 'x'));

    const auto result = registry.ApplyWorkerEvent(event, true);

    EXPECT_EQ(JobEventCode::kInvalidArgument, result.code);
    EXPECT_EQ(1U, result.acceptedRevision);
    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kFailed, record->state);
    EXPECT_EQ("任务结果超过 Master 存储限制", record->errorMessage);
    EXPECT_TRUE(record->resultJson.empty());
    EXPECT_EQ(0U, registry.TotalResultBytes());
}

TEST(JobRegistryTest, TotalResultBudgetEvictsOldTerminalJobs)
{
    auto now = std::chrono::steady_clock::time_point{};
    const auto storedResult = MakeResult(std::string(32, 'x'));
    JobRegistryOptions options;
    options.maxResultBytesPerJob = storedResult.size();
    options.maxTotalResultBytes = storedResult.size();
    options.clockNow = [&now]() { return now; };
    JobRegistry registry(options);
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-old")));
    auto oldEvent = MakeEvent("job-old", 1, JobState::kSucceeded, 100);
    oldEvent.resultJson = storedResult;
    ASSERT_EQ(JobEventCode::kOk, registry.ApplyWorkerEvent(oldEvent, true).code);
    now += std::chrono::seconds(1);
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-new")));
    auto newEvent = MakeEvent("job-new", 1, JobState::kSucceeded, 100);
    newEvent.resultJson = storedResult;

    EXPECT_EQ(JobEventCode::kOk, registry.ApplyWorkerEvent(newEvent, true).code);
    EXPECT_FALSE(registry.FindJob("job-old").has_value());
    EXPECT_TRUE(registry.FindJob("job-new").has_value());
    EXPECT_EQ(storedResult.size(), registry.TotalResultBytes());
}

TEST(JobRegistryTest, ReplacingResultUsesOnlyByteDelta)
{
    const auto largeResult = MakeResult(std::string(32, 'x'));
    const auto smallResult = MakeResult("x");
    JobRegistryOptions options;
    options.maxResultBytesPerJob = largeResult.size();
    options.maxTotalResultBytes = largeResult.size();
    JobRegistry registry(options);
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    auto runningEvent = MakeEvent("job-a", 1, JobState::kRunning, 50);
    runningEvent.resultJson = largeResult;
    ASSERT_EQ(JobEventCode::kOk, registry.ApplyWorkerEvent(runningEvent, true).code);
    auto succeededEvent = MakeEvent("job-a", 2, JobState::kSucceeded, 100);
    succeededEvent.resultJson = smallResult;

    EXPECT_EQ(JobEventCode::kOk, registry.ApplyWorkerEvent(succeededEvent, true).code);
    EXPECT_EQ(smallResult.size(), registry.TotalResultBytes());
}

TEST(JobRegistryTest, RepeatedTerminalEventDoesNotChangeResultByteAccounting)
{
    const auto storedResult = MakeResult(std::string(32, 'x'));
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    auto event = MakeEvent("job-a", 1, JobState::kSucceeded, 100);
    event.resultJson = storedResult;
    ASSERT_EQ(JobEventCode::kOk, registry.ApplyWorkerEvent(event, true).code);
    const std::size_t bytesAfterSuccess = registry.TotalResultBytes();
    event.revision = 2;
    event.resultJson = MakeResult(std::string(64, 'y'));

    EXPECT_EQ(JobEventCode::kAlreadyExists, registry.ApplyWorkerEvent(event, true).code);
    EXPECT_EQ(bytesAfterSuccess, registry.TotalResultBytes());
}

TEST(JobRegistryTest, ResultBudgetNeverEvictsActiveJob)
{
    const auto storedResult = MakeResult(std::string(32, 'x'));
    JobRegistryOptions options;
    options.maxResultBytesPerJob = storedResult.size();
    options.maxTotalResultBytes = storedResult.size();
    JobRegistry registry(options);
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-b")));
    auto firstEvent = MakeEvent("job-a", 1, JobState::kRunning, 50);
    firstEvent.resultJson = storedResult;
    ASSERT_EQ(JobEventCode::kOk, registry.ApplyWorkerEvent(firstEvent, true).code);
    auto secondEvent = MakeEvent("job-b", 1, JobState::kRunning, 50);
    secondEvent.resultJson = storedResult;

    EXPECT_EQ(JobEventCode::kInvalidArgument, registry.ApplyWorkerEvent(secondEvent, true).code);
    EXPECT_EQ(JobState::kRunning, registry.FindJob("job-a")->state);
    EXPECT_EQ(JobState::kFailed, registry.FindJob("job-b")->state);
    EXPECT_EQ(storedResult.size(), registry.TotalResultBytes());
}

TEST(JobRegistryTest, AsyncLifecycleCreatesRunsAndCompletesWithoutWorkerBinding)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob("async-job", "model/7"));
    const auto pending = registry.FindJob("async-job");
    ASSERT_TRUE(pending.has_value());
    EXPECT_EQ(JobState::kPending, pending->state);
    EXPECT_TRUE(pending->workerEndpoint.empty());

    ASSERT_TRUE(registry.MarkRunning("async-job"));
    ASSERT_TRUE(registry.CompleteJob("async-job", true, R"({"done":true})", "ok"));
    const auto completed = registry.FindJob("async-job");
    ASSERT_TRUE(completed.has_value());
    EXPECT_EQ(JobState::kSucceeded, completed->state);
    EXPECT_EQ(100U, completed->progressPercent);
    EXPECT_EQ(R"({"done":true})", completed->resultJson);
    EXPECT_FALSE(registry.RemovePendingJob("async-job"));
}

TEST(JobRegistryTest, QueueRejectionCanRemoveOnlyPendingJob)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob("pending-job", "model/7"));
    EXPECT_TRUE(registry.RemovePendingJob("pending-job"));
    EXPECT_FALSE(registry.FindJob("pending-job").has_value());

    ASSERT_TRUE(registry.CreatePendingJob("running-job", "model/7"));
    ASSERT_TRUE(registry.MarkRunning("running-job"));
    EXPECT_FALSE(registry.RemovePendingJob("running-job"));
    EXPECT_TRUE(registry.CompleteJob("running-job", false, "", "执行失败"));
    EXPECT_EQ(JobState::kFailed, registry.FindJob("running-job")->state);
}

}  // namespace
}  // namespace dcp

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

dcp::v1::ReportJobEventRequest MakeEvent(const std::string& jobId, std::uint64_t revision, dcp::v1::JobState state,
                                         std::uint32_t progressPercent)
{
    dcp::v1::ReportJobEventRequest event;
    event.set_endpoint("worker-a");
    event.set_worker_instance_id("instance-a");
    event.set_job_id(jobId);
    event.set_event_revision(revision);
    event.set_state(state);
    event.set_progress_percent(progressPercent);
    return event;
}

TEST(JobRegistryTest, CreatesFindsAndRejectsDuplicateJobs)
{
    JobRegistry registry;
    EXPECT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    EXPECT_FALSE(registry.CreatePendingJob(MakePendingJob("job-a")));

    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_PENDING, record->state);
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
    record.state = dcp::v1::JOB_STATE_RUNNING;
    EXPECT_FALSE(registry.CreatePendingJob(record));
    record = MakePendingJob("job-a");
    record.acceptedEventRevision = 1;
    EXPECT_FALSE(registry.CreatePendingJob(record));
    EXPECT_EQ(0U, registry.JobCount());
}

TEST(JobRegistryTest, RejectsMissingJobAndMismatchedWorkerWithoutMutation)
{
    JobRegistry registry;
    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND,
              registry.ApplyWorkerEvent(MakeEvent("missing", 1, dcp::v1::JOB_STATE_RUNNING, 10), true).code);
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));

    auto event = MakeEvent("job-a", 1, dcp::v1::JOB_STATE_RUNNING, 10);
    event.set_worker_instance_id("instance-old");
    const JobEventApplyResult result = registry.ApplyWorkerEvent(event, true);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, result.code);
    EXPECT_EQ(0U, result.acceptedRevision);
    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_PENDING, record->state);
}

TEST(JobRegistryTest, HandlesDuplicateBeforeUnavailableWorker)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK,
              registry.ApplyWorkerEvent(MakeEvent("job-a", 5, dcp::v1::JOB_STATE_RUNNING, 20), true).code);

    const JobEventApplyResult duplicate =
        registry.ApplyWorkerEvent(MakeEvent("job-a", 5, dcp::v1::JOB_STATE_RUNNING, 20), false);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_ALREADY_EXISTS, duplicate.code);
    EXPECT_EQ(5U, duplicate.acceptedRevision);
    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_RUNNING, record->state);
    EXPECT_EQ(20U, record->progressPercent);
}

TEST(JobRegistryTest, PreservesTerminalJobBeforeUnavailableWorkerCheck)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK,
              registry.ApplyWorkerEvent(MakeEvent("job-a", 1, dcp::v1::JOB_STATE_SUCCEEDED, 100), true).code);

    const JobEventApplyResult result =
        registry.ApplyWorkerEvent(MakeEvent("job-a", 2, dcp::v1::JOB_STATE_RUNNING, 50), false);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_ALREADY_EXISTS, result.code);
    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_SUCCEEDED, record->state);
    EXPECT_EQ(1U, record->acceptedEventRevision);
}

TEST(JobRegistryTest, NewEventFromUnavailableWorkerFailsWithoutAdvancingRevision)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));

    const JobEventApplyResult result =
        registry.ApplyWorkerEvent(MakeEvent("job-a", 1, dcp::v1::JOB_STATE_RUNNING, 10), false);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, result.code);
    EXPECT_EQ(0U, result.acceptedRevision);
    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
    EXPECT_EQ(100U, record->progressPercent);
    EXPECT_EQ(0U, record->acceptedEventRevision);
}

TEST(JobRegistryTest, RejectsInvalidTransitionAndProgressRegression)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK,
              registry.ApplyWorkerEvent(MakeEvent("job-a", 1, dcp::v1::JOB_STATE_RUNNING, 50), true).code);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT,
              registry.ApplyWorkerEvent(MakeEvent("job-a", 2, dcp::v1::JOB_STATE_RUNNING, 49), true).code);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT,
              registry.ApplyWorkerEvent(MakeEvent("job-a", 2, dcp::v1::JOB_STATE_RUNNING, 101), true).code);
    auto failedEvent = MakeEvent("job-a", 2, dcp::v1::JOB_STATE_FAILED, 100);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, registry.ApplyWorkerEvent(failedEvent, true).code);
    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(1U, record->acceptedEventRevision);
    EXPECT_EQ(50U, record->progressPercent);
}

TEST(JobRegistryTest, AppliesOnlyFetchedValidRefreshWithoutAdvancingEventRevision)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK,
              registry.ApplyWorkerEvent(MakeEvent("job-a", 3, dcp::v1::JOB_STATE_RUNNING, 25), true).code);
    const WorkerDispatchTarget worker{"worker-a", "instance-a"};

    EXPECT_FALSE(registry.ApplyWorkerRefresh("job-a", worker, RefreshTaskResult{}));
    RefreshTaskResult refresh;
    refresh.fetched = true;
    refresh.state = dcp::v1::JOB_STATE_SUCCEEDED;
    refresh.progressPercent = 100;
    (*refresh.result.mutable_fields())["value"].set_string_value("done");
    EXPECT_TRUE(registry.ApplyWorkerRefresh("job-a", worker, refresh));

    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_SUCCEEDED, record->state);
    EXPECT_EQ(3U, record->acceptedEventRevision);
    EXPECT_EQ("done", record->result.fields().at("value").string_value());
}

TEST(JobRegistryTest, WorkerRefreshAcceptsFailedStateWithoutErrorText)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK,
              registry.ApplyWorkerEvent(MakeEvent("job-a", 3, dcp::v1::JOB_STATE_RUNNING, 25), true).code);
    const WorkerDispatchTarget worker{"worker-a", "instance-a"};
    RefreshTaskResult refresh;
    refresh.fetched = true;
    refresh.state = dcp::v1::JOB_STATE_FAILED;
    refresh.progressPercent = 100;

    EXPECT_TRUE(registry.ApplyWorkerRefresh("job-a", worker, refresh));

    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
    EXPECT_TRUE(record->errorMessage.empty());
    EXPECT_EQ(3U, record->acceptedEventRevision);
}

TEST(JobRegistryTest, DispatchFailureDoesNotOverwriteTerminalEvent)
{
    JobRegistry registry;
    ASSERT_TRUE(registry.CreatePendingJob(MakePendingJob("job-a")));
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK,
              registry.ApplyWorkerEvent(MakeEvent("job-a", 1, dcp::v1::JOB_STATE_SUCCEEDED, 100), true).code);

    EXPECT_FALSE(registry.ApplyDispatchFailure("job-a", "late dispatch failure"));
    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_SUCCEEDED, record->state);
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

    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, registry.FindJob("job-a")->state);
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, registry.FindJob("job-b")->state);
    EXPECT_EQ(dcp::v1::JOB_STATE_PENDING, registry.FindJob("job-c")->state);
    EXPECT_EQ(1U, registry.ListActiveJobs().size());
}

}  // namespace
}  // namespace dcp

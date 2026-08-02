/**
 * @file WorkerTypesTest.cpp
 * @brief Master 进程内 WorkerTypes 与 JobTypes 统一类型测试
 */

#include <gtest/gtest.h>

#include "Job/JobTypes.h"
#include "Worker/WorkerTypes.h"

namespace {

using namespace dcp;

TEST(WorkerTypes, WorkerSessionEquality)
{
    WorkerSession sessionA{"10.0.0.1:8000", "uuid-1"};
    WorkerSession sessionB{"10.0.0.1:8000", "uuid-1"};
    WorkerSession sessionC{"10.0.0.1:8000", "uuid-2"};

    EXPECT_EQ(sessionA, sessionB);
    EXPECT_NE(sessionA, sessionC);
}

TEST(WorkerTypes, WorkerSessionInequalityByEndpoint)
{
    WorkerSession sessionA{"10.0.0.1:8000", "uuid-1"};
    WorkerSession sessionB{"10.0.0.2:8000", "uuid-1"};

    EXPECT_NE(sessionA, sessionB);
}

TEST(WorkerTypes, WorkerSessionHashConsistency)
{
    WorkerSession sessionA{"10.0.0.1:8000", "uuid-1"};
    WorkerSession sessionB{"10.0.0.1:8000", "uuid-1"};

    WorkerSessionHash hasher;
    EXPECT_EQ(hasher(sessionA), hasher(sessionB));
}

TEST(WorkerTypes, WorkerSessionSetDedup)
{
    WorkerSessionSet sessions;
    sessions.insert({"10.0.0.1:8000", "uuid-1"});
    sessions.insert({"10.0.0.1:8000", "uuid-1"});
    sessions.insert({"10.0.0.1:8000", "uuid-2"});

    EXPECT_EQ(sessions.size(), 2U);
}

TEST(WorkerTypes, WorkerDispatchTargetFields)
{
    WorkerDispatchTarget target;
    target.endpoint = "10.0.0.1:9000";
    target.workerInstanceId = "inst-abc";

    EXPECT_EQ(target.endpoint, "10.0.0.1:9000");
    EXPECT_EQ(target.workerInstanceId, "inst-abc");
}

TEST(JobTypes, JobRecordDefaultState)
{
    JobRecord record;
    EXPECT_EQ(record.state, JobState::kPending);
    EXPECT_EQ(record.progressPercent, 0U);
    EXPECT_EQ(record.acceptedEventRevision, 0U);
    EXPECT_FALSE(record.finishedAt.has_value());
}

TEST(JobTypes, WorkerJobEventFields)
{
    WorkerJobEvent event;
    event.endpoint = "10.0.0.1:8000";
    event.workerInstanceId = "uuid-1";
    event.jobId = "job-123";
    event.revision = 5;
    event.state = JobState::kRunning;
    event.progressPercent = 50;

    EXPECT_EQ(event.endpoint, "10.0.0.1:8000");
    EXPECT_EQ(event.workerInstanceId, "uuid-1");
    EXPECT_EQ(event.jobId, "job-123");
    EXPECT_EQ(event.revision, 5U);
    EXPECT_EQ(event.state, JobState::kRunning);
    EXPECT_EQ(event.progressPercent, 50U);
}

TEST(JobTypes, JobRefreshDataDefault)
{
    JobRefreshData refreshData;
    EXPECT_FALSE(refreshData.fetched);
    EXPECT_EQ(refreshData.state, JobState::kPending);
    EXPECT_EQ(refreshData.progressPercent, 0U);
}

TEST(JobTypes, JobEventApplyResultDefault)
{
    JobEventApplyResult result;
    EXPECT_EQ(result.code, JobEventCode::kInternalError);
    EXPECT_EQ(result.acceptedRevision, 0U);
}

TEST(JobTypes, JobStateValues)
{
    EXPECT_NE(JobState::kPending, JobState::kRunning);
    EXPECT_NE(JobState::kRunning, JobState::kSucceeded);
    EXPECT_NE(JobState::kSucceeded, JobState::kFailed);
}

}  // namespace

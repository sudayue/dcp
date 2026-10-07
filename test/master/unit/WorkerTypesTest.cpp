/**
 * @file WorkerTypesTest.cpp
 * @brief Master 进程内 WorkerTypes 与 JobTypes 统一类型测试
 */

#include <gtest/gtest.h>

#include "core/job/JobTypes.h"
#include "core/node/WorkerTypes.h"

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
    EXPECT_FALSE(record.result);
    EXPECT_FALSE(record.resultExpired);
    EXPECT_FALSE(record.finishedAt.has_value());
}

TEST(JobTypes, JobStateValues)
{
    EXPECT_NE(JobState::kPending, JobState::kRunning);
    EXPECT_NE(JobState::kRunning, JobState::kSucceeded);
    EXPECT_NE(JobState::kSucceeded, JobState::kFailed);
}

}  // namespace

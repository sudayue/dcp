/**
 * @file NodeTypesTest.cpp
 * @brief Master 进程内 NodeTypes 与 JobTypes 统一类型测试
 */

#include <gtest/gtest.h>

#include "job/JobTypes.h"
#include "node/NodeTypes.h"

namespace {

using namespace dcp;

TEST(NodeTypes, WorkerSessionEquality)
{
    NodeSessionIdentity sessionA{"10.0.0.1:8000", "uuid-1"};
    NodeSessionIdentity sessionB{"10.0.0.1:8000", "uuid-1"};
    NodeSessionIdentity sessionC{"10.0.0.1:8000", "uuid-2"};

    EXPECT_EQ(sessionA, sessionB);
    EXPECT_NE(sessionA, sessionC);
}

TEST(NodeTypes, WorkerSessionInequalityByEndpoint)
{
    NodeSessionIdentity sessionA{"10.0.0.1:8000", "uuid-1"};
    NodeSessionIdentity sessionB{"10.0.0.2:8000", "uuid-1"};

    EXPECT_NE(sessionA, sessionB);
}

TEST(NodeTypes, SnapshotEqualityUsesAdvertisementValuesAcrossIndependentStorage)
{
    PluginInstanceAdvertisement instance;
    instance.instanceName = "acoustic";
    const NodeSnapshot original{{"node", "instance"}, 1, {instance}, true};
    NodeSnapshot independent{{"node", "instance"}, 1, {instance}, true};
    ASSERT_NE(original.instanceSnapshot, independent.instanceSnapshot);
    EXPECT_EQ(original, independent);
    instance.instanceName = "changed";
    independent.instanceSnapshot = std::make_shared<const std::vector<PluginInstanceAdvertisement>>(
        std::vector<PluginInstanceAdvertisement>{instance}
    );
    EXPECT_FALSE(original == independent);
    const NodeSnapshot empty{{"node", "instance"}, 1, {}, true};
    auto absent = empty;
    absent.instanceSnapshot.reset();
    EXPECT_EQ(empty, absent);
}

TEST(NodeTypes, NodeSessionIdentityHashConsistency)
{
    NodeSessionIdentity sessionA{"10.0.0.1:8000", "uuid-1"};
    NodeSessionIdentity sessionB{"10.0.0.1:8000", "uuid-1"};

    NodeSessionIdentityHash hasher;
    EXPECT_EQ(hasher(sessionA), hasher(sessionB));
}

TEST(NodeTypes, NodeSessionIdentitySetDedup)
{
    NodeSessionIdentitySet sessions;
    sessions.insert({"10.0.0.1:8000", "uuid-1"});
    sessions.insert({"10.0.0.1:8000", "uuid-1"});
    sessions.insert({"10.0.0.1:8000", "uuid-2"});

    EXPECT_EQ(sessions.size(), 2U);
}

TEST(NodeTypes, WorkerDispatchTargetFields)
{
    NodeDispatchTarget target;
    target.endpoint = "10.0.0.1:9000";
    target.nodeInstanceId = "inst-abc";

    EXPECT_EQ(target.endpoint, "10.0.0.1:9000");
    EXPECT_EQ(target.nodeInstanceId, "inst-abc");
}

TEST(JobTypes, JobRecordDefaultState)
{
    JobRecord record;
    EXPECT_EQ(record.State(), JobState::kPending);
    EXPECT_FALSE(record.Result());
    EXPECT_FALSE(record.ResultExpired());
}

TEST(JobTypes, JobStateValues)
{
    EXPECT_NE(JobState::kPending, JobState::kRunning);
    EXPECT_NE(JobState::kRunning, JobState::kSucceeded);
    EXPECT_NE(JobState::kSucceeded, JobState::kFailed);
}

}  // namespace

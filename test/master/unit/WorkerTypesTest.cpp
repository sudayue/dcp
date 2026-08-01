/**
 * @file WorkerTypesTest.cpp
 * @brief Master 进程内 WorkerTypes 与 JobTypes 类型测试
 */

#include <gtest/gtest.h>

#include "Job/JobTypes.h"
#include "Worker/WorkerTypes.h"

namespace {

using namespace dcp::master;

TEST(WorkerTypes, WorkerSessionEquality)
{
    WorkerSession sessionA{"10.0.0.1:8000", "uuid-1"};
    WorkerSession sessionB{"10.0.0.1:8000", "uuid-1"};
    WorkerSession sessionC{"10.0.0.1:8000", "uuid-2"};

    EXPECT_EQ(sessionA, sessionB);
    EXPECT_NE(sessionA, sessionC);
}

TEST(WorkerTypes, MakeRouteKeyModel)
{
    EXPECT_EQ(MakeRouteKey(PluginKind::kModel, 42), "model/42");
}

TEST(WorkerTypes, MakeRouteKeyHost)
{
    EXPECT_EQ(MakeRouteKey(PluginKind::kHost, 7), "host/7");
}

TEST(WorkerTypes, RoutesOfPluginView)
{
    PluginView plugin;
    plugin.pluginId = 10;
    plugin.kind = PluginKind::kModel;

    auto routes = RoutesOf(plugin);
    ASSERT_EQ(routes.size(), 1U);
    EXPECT_EQ(routes[0], "model/10");
}

TEST(WorkerTypes, WorkerSelectResultDefault)
{
    WorkerSelectResult result;
    EXPECT_EQ(result.status, WorkerSelectStatus::kRouteNotFound);
    EXPECT_FALSE(result.worker.has_value());
}

TEST(WorkerTypes, WorkerViewDefaultState)
{
    WorkerView view;
    EXPECT_EQ(view.state, WorkerState::kOnline);
    EXPECT_EQ(view.revision, 0U);
    EXPECT_EQ(view.activeTasks, 0U);
    EXPECT_TRUE(view.plugins.empty());
}

TEST(WorkerTypes, CalculateCommandFields)
{
    CalculateCommand command;
    command.routeKey = "model/1";
    command.payloadJson = R"({"x":1})";

    EXPECT_EQ(command.routeKey, "model/1");
    EXPECT_EQ(command.payloadJson, R"({"x":1})");
}

TEST(WorkerTypes, WorkerCallErrorDefault)
{
    CalculateResult result;
    EXPECT_EQ(result.error, WorkerCallError::kInternal);
    EXPECT_TRUE(result.resultJson.empty());
}

TEST(JobTypes, JobRecordDefaultState)
{
    JobRecord record;
    EXPECT_EQ(record.state, JobState::kPending);
    EXPECT_EQ(record.progressPercent, 0U);
    EXPECT_EQ(record.acceptedRevision, 0U);
}

TEST(JobTypes, WorkerJobEventFields)
{
    WorkerJobEvent event;
    event.worker = WorkerSession{"10.0.0.1:8000", "uuid-1"};
    event.jobId = "job-123";
    event.revision = 5;
    event.state = JobState::kRunning;
    event.progressPercent = 50;

    EXPECT_EQ(event.worker.endpoint, "10.0.0.1:8000");
    EXPECT_EQ(event.jobId, "job-123");
    EXPECT_EQ(event.revision, 5U);
    EXPECT_EQ(event.state, JobState::kRunning);
    EXPECT_EQ(event.progressPercent, 50U);
}

TEST(JobTypes, JobStateTransitions)
{
    JobRecord record;
    record.state = JobState::kPending;
    EXPECT_EQ(record.state, JobState::kPending);

    record.state = JobState::kRunning;
    EXPECT_EQ(record.state, JobState::kRunning);

    record.state = JobState::kSucceeded;
    EXPECT_EQ(record.state, JobState::kSucceeded);
}

}  // namespace

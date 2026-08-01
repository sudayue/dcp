#include <memory>
#include <string>

#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginClient.h"
#include "Plugin/PluginService.h"
#include "Scheduler/WorkerChannelPool.h"
#include "Task/TaskRpc.h"
#include "Task/TaskService.h"
#include "Worker/WorkerClient.h"

namespace dcp {
namespace {

class WorkerInstanceRoutingTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_service.SetReady(true);
        ASSERT_EQ(0, m_server.AddService(&m_service, brpc::SERVER_DOESNT_OWN_SERVICE));
        brpc::ServerOptions serverOptions;
        serverOptions.idle_timeout_sec = -1;
        ASSERT_EQ(0, m_server.Start("127.0.0.1:0", &serverOptions));

        WorkerChannelOptions channelOptions;
        channelOptions.connectTimeoutMs = 100;
        channelOptions.timeoutMs = 100;
        channelOptions.maxRetry = 0;
        m_channelPool = std::make_unique<WorkerChannelPool>(channelOptions);
        WorkerClientOptions clientOptions;
        clientOptions.getTaskTimeoutMs = 100;
        m_workerClient = std::make_unique<WorkerClient>(*m_channelPool, clientOptions);
    }

    void TearDown() override
    {
        m_workerClient.reset();
        m_channelPool.reset();
        m_server.Stop(0);
        m_server.Join();
    }

    WorkerDispatchTarget PreviousInstanceTarget() const
    {
        return {"127.0.0.1:" + std::to_string(m_server.listen_address().port), "worker-instance-a"};
    }

    PluginDirectory m_pluginDirectory;
    PluginClient m_pluginClient;
    PluginService m_pluginService{{}, m_pluginDirectory, m_pluginClient};
    TaskService m_taskService{TaskServiceOptions{}, m_pluginService};
    TaskRpc m_service{&m_taskService, "worker-instance-b"};
    brpc::Server m_server;
    std::unique_ptr<WorkerChannelPool> m_channelPool;
    std::unique_ptr<WorkerClient> m_workerClient;
};

TEST_F(WorkerInstanceRoutingTest, ReusedEndpointRejectsRequestsBoundToPreviousWorkerInstance)
{
    const WorkerDispatchTarget target = PreviousInstanceTarget();

    const RouteJobDispatchResult startResult =
        m_workerClient->StartTask(StartTaskCommand{target, "job-a", "model/7", "{}"});
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, startResult.code);
    EXPECT_EQ("Worker 实例已变更", startResult.message);

    const RouteCalculationDispatchResult calculationResult =
        m_workerClient->CalculateTask(CalculateTaskCommand{target, "model/7", "{}"});
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, calculationResult.code);
    EXPECT_EQ("Worker 实例已变更", calculationResult.message);

    const RefreshTaskResult refreshResult = m_workerClient->GetTask(GetTaskCommand{target, "job-a"});
    EXPECT_FALSE(refreshResult.fetched);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, refreshResult.code);
    EXPECT_EQ("Worker 实例已变更", refreshResult.message);
}

}  // namespace
}  // namespace dcp

/**
 * @file WorkerExecutionV2RpcTest.cpp
 * @brief Worker v2 同步执行 RPC Adapter 映射测试
 */

#include <chrono>

#include <gtest/gtest.h>

#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"
#include "Task/TaskService.h"
#include "Task/WorkerExecutionV2Rpc.h"

namespace dcp {
namespace {

class WorkerExecutionV2RpcTest : public ::testing::Test
{
protected:
    WorkerExecutionV2RpcTest()
        : m_pluginService(PluginServiceOptions{}, m_directory,
                          [&](const worker::PluginTarget& target, std::string_view payload) {
                              return m_client.Calculate(target, payload);
                          }),
          m_taskService(TaskServiceOptions{}, m_pluginService),
          m_rpc(&m_taskService, "worker-instance-a")
    {
    }

    PluginDirectory m_directory;
    PluginClient m_client;
    PluginService m_pluginService;
    TaskService m_taskService;
    WorkerExecutionV2Rpc m_rpc;
};

TEST_F(WorkerExecutionV2RpcTest, ProbeReturnsWorkerIdentityAndCapacityBeforeReady)
{
    dcp::worker::v2::WorkerProbeRequest request;
    dcp::worker::v2::WorkerProbeResponse response;

    m_rpc.WorkerProbe(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.instance_id(), "worker-instance-a");
    EXPECT_EQ(response.capacity(), 4U);
}

TEST_F(WorkerExecutionV2RpcTest, MissingOrWrongIdentityIsRejectedBeforeTaskService)
{
    ASSERT_TRUE(m_taskService.Start());
    m_rpc.SetReady(true);
    for (const auto identity : {"", "old-worker"}) {
        dcp::worker::v2::WorkerCalculateRequest request;
        request.set_expected_instance_id(identity);
        request.set_data("无效 JSON，身份检查必须先执行");
        dcp::worker::v2::WorkerCalculateResponse response;
        m_rpc.Calculate(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.success());
        EXPECT_EQ(dcp::worker::v2::WorkerCalculateResponse::INSTANCE_MISMATCH, response.error_code());
        EXPECT_EQ(0U, m_taskService.ActiveTaskCount());
    }
}

TEST_F(WorkerExecutionV2RpcTest, CalculateRejectsRequestsBeforeReady)
{
    dcp::worker::v2::WorkerCalculateRequest request;
    request.set_expected_instance_id("worker-instance-a");
    request.set_route_key("model/7");
    request.set_data("{}");
    dcp::worker::v2::WorkerCalculateResponse response;

    m_rpc.Calculate(nullptr, &request, &response, nullptr);

    EXPECT_FALSE(response.success());
    EXPECT_EQ(response.message(), "Worker 尚未就绪");
    EXPECT_EQ(response.error_code(), dcp::worker::v2::WorkerCalculateResponse::UNAVAILABLE);
}

TEST_F(WorkerExecutionV2RpcTest, CalculateMapsTaskServiceFailureWithoutNewBusinessPath)
{
    ASSERT_TRUE(m_taskService.Start());
    m_rpc.SetReady(true);
    dcp::worker::v2::WorkerCalculateRequest request;
    request.set_expected_instance_id("worker-instance-a");
    request.set_route_key("model/7");
    request.set_data("{}");
    dcp::worker::v2::WorkerCalculateResponse response;

    m_rpc.Calculate(nullptr, &request, &response, nullptr);

    EXPECT_FALSE(response.success());
    EXPECT_EQ(response.message(), "route_key 没有可用 Plugin");
    EXPECT_EQ(response.error_code(), dcp::worker::v2::WorkerCalculateResponse::NOT_FOUND);
    m_taskService.Stop();
}

}  // namespace
}  // namespace dcp

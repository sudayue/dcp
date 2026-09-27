/**
 * @file WorkerExecutionV2RpcTest.cpp
 * @brief Worker v2 同步执行 RPC Adapter 映射测试
 */

#include <chrono>
#include <future>

#include <gtest/gtest.h>

#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"
#include "Task/TaskService.h"
#include "Task/WorkerExecutionV2Rpc.h"

namespace dcp {
namespace {
class Completion final : public google::protobuf::Closure
{
public:
    void Run() override { m_done.set_value(); }
    void Wait() { m_done.get_future().get(); }
    auto Future() { return m_done.get_future(); }

private:
    std::promise<void> m_done;
};

class WorkerExecutionV2RpcTest : public ::testing::Test
{
protected:
    WorkerExecutionV2RpcTest()
        : m_pluginService(
              PluginServiceOptions{}, m_directory,
              [&](worker::PluginTarget target, std::string payload, execution_contract::ExecutionDone done) {
                  m_client.CalculateAsync(std::move(target), std::move(payload), std::move(done));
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
        Completion completion;
        m_rpc.Calculate(nullptr, &request, &response, &completion);
        completion.Wait();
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

    Completion completion;
    m_rpc.Calculate(nullptr, &request, &response, &completion);
    completion.Wait();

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

    Completion completion;
    m_rpc.Calculate(nullptr, &request, &response, &completion);
    completion.Wait();

    EXPECT_FALSE(response.success());
    EXPECT_EQ(response.message(), "route_key 没有可用 Plugin");
    EXPECT_EQ(response.error_code(), dcp::worker::v2::WorkerCalculateResponse::NOT_FOUND);
    m_taskService.Stop();
}

TEST(WorkerExecutionV2RpcAsyncTest, HandlerReturnsWithPermitHeldAndCopiesRequest)
{
    PluginDirectory directory;
    worker::RegisterPluginCommand registration;
    registration.identity = {{PluginType::kModel, "", 7}, "测试模型"};
    registration.instanceId = "plugin-instance";
    registration.rpcEndpoint = "127.0.0.1:12345";
    ASSERT_TRUE(directory.ReplaceVerified(registration).IsSuccess());
    execution_contract::ExecutionDone pending;
    std::string received;
    PluginService plugins({}, directory,
                          [&](worker::PluginTarget, std::string payload, execution_contract::ExecutionDone done) {
                              received = std::move(payload);
                              pending = std::move(done);
                          });
    TaskService tasks({1}, plugins);
    ASSERT_TRUE(tasks.Start());
    WorkerExecutionV2Rpc rpc(&tasks, "worker-instance");
    rpc.SetReady(true);
    dcp::worker::v2::WorkerCalculateRequest request;
    request.set_expected_instance_id("worker-instance");
    request.set_route_key("model/7");
    request.set_data(R"({"owned":true})");
    dcp::worker::v2::WorkerCalculateResponse response;
    Completion completion;
    auto replied = completion.Future();
    rpc.Calculate(nullptr, &request, &response, &completion);
    request.Clear();
    EXPECT_EQ(1U, tasks.ActiveTaskCount());
    EXPECT_EQ(R"({"owned":true})", received);
    EXPECT_EQ(std::future_status::timeout, replied.wait_for(std::chrono::milliseconds(20)));
    auto done = std::move(pending);
    done(execution_contract::ExecutionOutcome::Succeeded(received, "完成"));
    done = {};
    replied.get();
    tasks.Stop();
    EXPECT_TRUE(response.success());
    EXPECT_EQ(received, response.data());
    EXPECT_EQ(0U, tasks.ActiveTaskCount());
}

}  // namespace
}  // namespace dcp

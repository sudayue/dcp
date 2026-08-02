/**
 * @file TaskRpcTest.cpp
 * @brief TaskRpc（Proto 适配层）单元测试
 */

#include <chrono>
#include <string>

#include <gtest/gtest.h>

#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"
#include "Task/TaskRpc.h"
#include "Task/TaskService.h"

namespace dcp {
namespace {

void ExpectStatus(const dcp::v1::OperationStatus& status, dcp::v1::OperationCode code, const std::string& message)
{
    EXPECT_EQ(code, status.code());
    EXPECT_EQ(message, status.message());
}

TEST(TaskRpcTest, StartTaskWithUnregisteredRouteReturnsStructuredNotFound)
{
    PluginDirectory directory;
    PluginClient client;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, directory, client);
    TaskService taskService(TaskServiceOptions{}, pluginService);
    TaskRpc rpc(&taskService, "worker-instance-a");
    rpc.SetReady(true);
    dcp::v1::StartTaskRequest request;
    request.set_job_id("job-1");
    request.set_route_key("model/7");
    request.set_payload_json("{}");
    request.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::StartTaskResponse response;

    rpc.StartTask(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, response.status().code());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, response.failure_reason());
}

TEST(TaskRpcTest, CalculateTaskWithUnregisteredRouteReturnsStructuredNotFound)
{
    PluginDirectory directory;
    PluginClient client;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, directory, client);
    TaskService taskService(TaskServiceOptions{}, pluginService);
    TaskRpc rpc(&taskService, "worker-instance-a");
    rpc.SetReady(true);
    dcp::v1::CalculateTaskRequest request;
    request.set_route_key("model/7");
    request.set_payload_json("{}");
    request.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::CalculateTaskResponse response;

    rpc.CalculateTask(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, response.status().code());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, response.failure_reason());
}

TEST(TaskRpcTest, RejectsRequestsWithoutExpectedWorkerInstanceId)
{
    PluginDirectory directory;
    PluginClient client;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, directory, client);
    TaskService taskService(TaskServiceOptions{}, pluginService);
    TaskRpc rpc(&taskService, "worker-instance-a");
    rpc.SetReady(true);
    dcp::v1::StartTaskRequest startRequest;
    dcp::v1::StartTaskResponse startResponse;
    dcp::v1::CalculateTaskRequest calculateRequest;
    dcp::v1::CalculateTaskResponse calculateResponse;
    dcp::v1::GetTaskRequest getRequest;
    dcp::v1::GetTaskResponse getResponse;

    rpc.StartTask(nullptr, &startRequest, &startResponse, nullptr);
    rpc.CalculateTask(nullptr, &calculateRequest, &calculateResponse, nullptr);
    rpc.GetTask(nullptr, &getRequest, &getResponse, nullptr);

    ExpectStatus(startResponse.status(), dcp::v1::OPERATION_CODE_INVALID_ARGUMENT,
                 "expected_worker_instance_id 不能为空");
    ExpectStatus(calculateResponse.status(), dcp::v1::OPERATION_CODE_INVALID_ARGUMENT,
                 "expected_worker_instance_id 不能为空");
    ExpectStatus(getResponse.status(), dcp::v1::OPERATION_CODE_INVALID_ARGUMENT,
                 "expected_worker_instance_id 不能为空");
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, startResponse.failure_reason());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, calculateResponse.failure_reason());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, getResponse.failure_reason());
}

TEST(TaskRpcTest, MissingComponentReturnsStructuredInternalFailure)
{
    TaskRpc rpc(nullptr, "worker-instance-a");
    dcp::v1::StartTaskRequest startRequest;
    dcp::v1::StartTaskResponse startResponse;
    dcp::v1::CalculateTaskRequest calculateRequest;
    dcp::v1::CalculateTaskResponse calculateResponse;
    dcp::v1::GetTaskRequest getRequest;
    dcp::v1::GetTaskResponse getResponse;

    rpc.StartTask(nullptr, &startRequest, &startResponse, nullptr);
    rpc.CalculateTask(nullptr, &calculateRequest, &calculateResponse, nullptr);
    rpc.GetTask(nullptr, &getRequest, &getResponse, nullptr);

    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_INTERNAL, startResponse.failure_reason());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_INTERNAL, calculateResponse.failure_reason());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_INTERNAL, getResponse.failure_reason());
}

TEST(TaskRpcTest, RejectsRequestsForDifferentWorkerInstance)
{
    PluginDirectory directory;
    PluginClient client;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, directory, client);
    TaskService taskService(TaskServiceOptions{}, pluginService);
    TaskRpc rpc(&taskService, "worker-instance-b");
    rpc.SetReady(true);
    dcp::v1::StartTaskRequest startRequest;
    startRequest.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::StartTaskResponse startResponse;
    dcp::v1::CalculateTaskRequest calculateRequest;
    calculateRequest.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::CalculateTaskResponse calculateResponse;
    dcp::v1::GetTaskRequest getRequest;
    getRequest.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::GetTaskResponse getResponse;

    rpc.StartTask(nullptr, &startRequest, &startResponse, nullptr);
    rpc.CalculateTask(nullptr, &calculateRequest, &calculateResponse, nullptr);
    rpc.GetTask(nullptr, &getRequest, &getResponse, nullptr);

    ExpectStatus(startResponse.status(), dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 实例已变更");
    ExpectStatus(calculateResponse.status(), dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 实例已变更");
    ExpectStatus(getResponse.status(), dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 实例已变更");
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_INSTANCE_MISMATCH, startResponse.failure_reason());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_INSTANCE_MISMATCH, calculateResponse.failure_reason());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_INSTANCE_MISMATCH, getResponse.failure_reason());
}

TEST(TaskRpcTest, GetTaskForMatchingWorkerInstanceReachesComponent)
{
    PluginDirectory directory;
    PluginClient client;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, directory, client);
    TaskService taskService(TaskServiceOptions{}, pluginService);
    TaskRpc rpc(&taskService, "worker-instance-a");
    rpc.SetReady(true);
    dcp::v1::GetTaskRequest request;
    request.set_job_id("job-1");
    request.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::GetTaskResponse response;

    rpc.GetTask(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, response.status().code());
}

TEST(TaskRpcTest, StoppedTaskServiceReturnsUnavailable)
{
    PluginDirectory directory;
    PluginClient client;
    PluginService pluginService(PluginServiceOptions{}, directory, client);
    TaskService taskService(TaskServiceOptions{}, pluginService);
    taskService.Stop();
    TaskRpc rpc(&taskService, "worker-instance-a");
    rpc.SetReady(true);
    dcp::v1::GetTaskRequest request;
    request.set_job_id("job-1");
    request.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::GetTaskResponse response;

    rpc.GetTask(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, response.status().code());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, response.failure_reason());
}

TEST(TaskRpcTest, NotReadyRejectsAllRpcsWithoutReachingTaskService)
{
    PluginDirectory directory;
    PluginClient client;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, directory, client);
    TaskServiceOptions taskOptions;
    taskOptions.maxTasks = 1;
    TaskService taskService(taskOptions, pluginService);
    TaskRpc rpc(&taskService, "worker-instance-a");
    // 默认 NotReady，未调用 SetReady

    dcp::v1::StartTaskRequest startRequest;
    startRequest.set_job_id("job-1");
    startRequest.set_payload_json("{}");
    startRequest.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::StartTaskResponse startResponse;
    dcp::v1::CalculateTaskRequest calculateRequest;
    calculateRequest.set_payload_json("{}");
    calculateRequest.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::CalculateTaskResponse calculateResponse;
    dcp::v1::GetTaskRequest getRequest;
    getRequest.set_job_id("job-1");
    getRequest.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::GetTaskResponse getResponse;

    rpc.StartTask(nullptr, &startRequest, &startResponse, nullptr);
    rpc.CalculateTask(nullptr, &calculateRequest, &calculateResponse, nullptr);
    rpc.GetTask(nullptr, &getRequest, &getResponse, nullptr);

    // 三个 RPC 均在 Ready 校验处短路：UNAVAILABLE + REJECTED + "Worker 尚未就绪"
    ExpectStatus(startResponse.status(), dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 尚未就绪");
    ExpectStatus(calculateResponse.status(), dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 尚未就绪");
    ExpectStatus(getResponse.status(), dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 尚未就绪");
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, startResponse.failure_reason());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, calculateResponse.failure_reason());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, getResponse.failure_reason());
    // 未触达 TaskService：无容量占用、无 binding
    EXPECT_EQ(0U, taskService.ActiveTaskCount());

    // SetReady(true) 后恢复：CalculateTask 触达 TaskService，空 route_key 返回 INVALID_ARGUMENT
    rpc.SetReady(true);
    dcp::v1::CalculateTaskResponse recoveredResponse;
    rpc.CalculateTask(nullptr, &calculateRequest, &recoveredResponse, nullptr);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, recoveredResponse.status().code());
    EXPECT_EQ(0U, taskService.ActiveTaskCount());

    // SetReady(false) 后再次拒绝
    rpc.SetReady(false);
    dcp::v1::CalculateTaskResponse blockedResponse;
    rpc.CalculateTask(nullptr, &calculateRequest, &blockedResponse, nullptr);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, blockedResponse.status().code());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, blockedResponse.failure_reason());
}

}  // namespace
}  // namespace dcp

#include <chrono>
#include <string>

#include <gtest/gtest.h>

#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"
#include "Task/TaskExecutor.h"
#include "Task/TaskService.h"

namespace dcp {
namespace {

void ExpectStatus(const dcp::v1::OperationStatus& status, dcp::v1::OperationCode code, const std::string& message)
{
    EXPECT_EQ(code, status.code());
    EXPECT_EQ(message, status.message());
}

TEST(TaskServiceTest, StartTaskWithoutRouteReturnsStructuredNotFound)
{
    PluginDirectory directory;
    PluginClient client;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, directory, client);
    TaskExecutor taskExecutor(pluginService);
    TaskService service(&taskExecutor, "worker-instance-a");
    service.SetReady(true);
    dcp::v1::StartTaskRequest request;
    request.set_job_id("job-1");
    request.set_route_key("model/7");
    request.set_payload_json("{}");
    request.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::StartTaskResponse response;

    service.StartTask(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, response.status().code());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, response.failure_reason());
}

TEST(TaskServiceTest, CalculateTaskWithoutRouteReturnsStructuredNotFound)
{
    PluginDirectory directory;
    PluginClient client;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, directory, client);
    TaskExecutor taskExecutor(pluginService);
    TaskService service(&taskExecutor, "worker-instance-a");
    service.SetReady(true);
    dcp::v1::CalculateTaskRequest request;
    request.set_route_key("model/7");
    request.set_payload_json("{}");
    request.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::CalculateTaskResponse response;

    service.CalculateTask(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, response.status().code());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, response.failure_reason());
}

TEST(TaskServiceTest, RejectsRequestsWithoutExpectedWorkerInstanceId)
{
    PluginDirectory directory;
    PluginClient client;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, directory, client);
    TaskExecutor taskExecutor(pluginService);
    TaskService service(&taskExecutor, "worker-instance-a");
    service.SetReady(true);
    dcp::v1::StartTaskRequest startRequest;
    dcp::v1::StartTaskResponse startResponse;
    dcp::v1::CalculateTaskRequest calculateRequest;
    dcp::v1::CalculateTaskResponse calculateResponse;
    dcp::v1::GetTaskRequest getRequest;
    dcp::v1::GetTaskResponse getResponse;

    service.StartTask(nullptr, &startRequest, &startResponse, nullptr);
    service.CalculateTask(nullptr, &calculateRequest, &calculateResponse, nullptr);
    service.GetTask(nullptr, &getRequest, &getResponse, nullptr);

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

TEST(TaskServiceTest, MissingComponentReturnsStructuredInternalFailure)
{
    TaskService service(nullptr, "worker-instance-a");
    dcp::v1::StartTaskRequest startRequest;
    dcp::v1::StartTaskResponse startResponse;
    dcp::v1::CalculateTaskRequest calculateRequest;
    dcp::v1::CalculateTaskResponse calculateResponse;
    dcp::v1::GetTaskRequest getRequest;
    dcp::v1::GetTaskResponse getResponse;

    service.StartTask(nullptr, &startRequest, &startResponse, nullptr);
    service.CalculateTask(nullptr, &calculateRequest, &calculateResponse, nullptr);
    service.GetTask(nullptr, &getRequest, &getResponse, nullptr);

    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_INTERNAL, startResponse.failure_reason());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_INTERNAL, calculateResponse.failure_reason());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_INTERNAL, getResponse.failure_reason());
}

TEST(TaskServiceTest, RejectsRequestsForDifferentWorkerInstance)
{
    PluginDirectory directory;
    PluginClient client;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, directory, client);
    TaskExecutor taskExecutor(pluginService);
    TaskService service(&taskExecutor, "worker-instance-b");
    service.SetReady(true);
    dcp::v1::StartTaskRequest startRequest;
    startRequest.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::StartTaskResponse startResponse;
    dcp::v1::CalculateTaskRequest calculateRequest;
    calculateRequest.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::CalculateTaskResponse calculateResponse;
    dcp::v1::GetTaskRequest getRequest;
    getRequest.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::GetTaskResponse getResponse;

    service.StartTask(nullptr, &startRequest, &startResponse, nullptr);
    service.CalculateTask(nullptr, &calculateRequest, &calculateResponse, nullptr);
    service.GetTask(nullptr, &getRequest, &getResponse, nullptr);

    ExpectStatus(startResponse.status(), dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 实例已变更");
    ExpectStatus(calculateResponse.status(), dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 实例已变更");
    ExpectStatus(getResponse.status(), dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 实例已变更");
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_INSTANCE_MISMATCH, startResponse.failure_reason());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_INSTANCE_MISMATCH, calculateResponse.failure_reason());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_INSTANCE_MISMATCH, getResponse.failure_reason());
}

TEST(TaskServiceTest, GetTaskForMatchingWorkerInstanceReachesComponent)
{
    PluginDirectory directory;
    PluginClient client;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, directory, client);
    TaskExecutor taskExecutor(pluginService);
    TaskService service(&taskExecutor, "worker-instance-a");
    service.SetReady(true);
    dcp::v1::GetTaskRequest request;
    request.set_job_id("job-1");
    request.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::GetTaskResponse response;

    service.GetTask(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, response.status().code());
}

TEST(TaskServiceTest, NotReadyRejectsAllRpcsWithoutReachingTaskExecutor)
{
    PluginDirectory directory;
    PluginClient client;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, directory, client);
    TaskExecutorOptions executorOptions;
    executorOptions.maxTasks = 1;
    TaskExecutor taskExecutor(pluginService, executorOptions);
    TaskService service(&taskExecutor, "worker-instance-a");
    // 默认 NotReady，未调用 SetReady

    dcp::v1::StartTaskRequest startRequest;
    startRequest.set_job_id("job-1");
    startRequest.set_route_key("model/7");
    startRequest.set_payload_json("{}");
    startRequest.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::StartTaskResponse startResponse;
    dcp::v1::CalculateTaskRequest calculateRequest;
    calculateRequest.set_route_key("model/7");
    calculateRequest.set_payload_json("{}");
    calculateRequest.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::CalculateTaskResponse calculateResponse;
    dcp::v1::GetTaskRequest getRequest;
    getRequest.set_job_id("job-1");
    getRequest.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::GetTaskResponse getResponse;

    service.StartTask(nullptr, &startRequest, &startResponse, nullptr);
    service.CalculateTask(nullptr, &calculateRequest, &calculateResponse, nullptr);
    service.GetTask(nullptr, &getRequest, &getResponse, nullptr);

    // 三个 RPC 均在 Ready 校验处短路：UNAVAILABLE + REJECTED + "Worker 尚未就绪"
    ExpectStatus(startResponse.status(), dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 尚未就绪");
    ExpectStatus(calculateResponse.status(), dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 尚未就绪");
    ExpectStatus(getResponse.status(), dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 尚未就绪");
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, startResponse.failure_reason());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, calculateResponse.failure_reason());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, getResponse.failure_reason());
    // 未触达 TaskExecutor：无容量占用、无 binding
    EXPECT_EQ(0U, taskExecutor.ActiveTaskCount());

    // SetReady(true) 后恢复：CalculateTask 触达 TaskExecutor，无注册 route 返回 NOT_FOUND
    service.SetReady(true);
    dcp::v1::CalculateTaskResponse recoveredResponse;
    service.CalculateTask(nullptr, &calculateRequest, &recoveredResponse, nullptr);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, recoveredResponse.status().code());
    EXPECT_EQ(0U, taskExecutor.ActiveTaskCount());

    // SetReady(false) 后再次拒绝
    service.SetReady(false);
    dcp::v1::CalculateTaskResponse blockedResponse;
    service.CalculateTask(nullptr, &calculateRequest, &blockedResponse, nullptr);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, blockedResponse.status().code());
    EXPECT_EQ(dcp::v1::WORKER_FAILURE_REASON_REJECTED, blockedResponse.failure_reason());
}

}  // namespace
}  // namespace dcp

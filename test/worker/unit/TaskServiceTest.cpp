#include <string>

#include <gtest/gtest.h>

#include "Plugin/PluginManager.h"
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
    PluginManager pluginManager;
    TaskExecutor taskExecutor(pluginManager);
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
    PluginManager pluginManager;
    TaskExecutor taskExecutor(pluginManager);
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
    PluginManager pluginManager;
    TaskExecutor taskExecutor(pluginManager);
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
    PluginManager pluginManager;
    TaskExecutor taskExecutor(pluginManager);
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
    PluginManager pluginManager;
    TaskExecutor taskExecutor(pluginManager);
    TaskService service(&taskExecutor, "worker-instance-a");
    service.SetReady(true);
    dcp::v1::GetTaskRequest request;
    request.set_job_id("job-1");
    request.set_expected_worker_instance_id("worker-instance-a");
    dcp::v1::GetTaskResponse response;

    service.GetTask(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, response.status().code());
}

}  // namespace
}  // namespace dcp

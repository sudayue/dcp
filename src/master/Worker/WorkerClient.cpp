/**
 * @file WorkerClient.cpp
 * @brief 远程 Worker 执行 Adapter 实现
 */

#include "WorkerClient.h"

#include <brpc/controller.h>

#include "worker_execution.pb.h"

namespace dcp {

WorkerClient::WorkerClient(WorkerChannelPool& channelPool, const WorkerClientOptions& options)
    : m_channelPool(channelPool), m_options(options)
{
}

RouteJobDispatchResult WorkerClient::StartTask(const StartTaskCommand& command)
{
    brpc::Channel* channel = m_channelPool.GetChannel(command.target.endpoint);
    if (channel == nullptr) {
        return {dcp::v1::OPERATION_CODE_UNAVAILABLE, "无法连接选定的 Worker"};
    }

    dcp::v1::WorkerExecutionService_Stub stub(channel);
    brpc::Controller controller;
    dcp::v1::StartTaskRequest request;
    request.set_job_id(command.jobId);
    request.set_route_key(command.routeKey);
    request.set_payload_json(command.payloadJson);
    request.set_expected_worker_instance_id(command.target.workerInstanceId);
    dcp::v1::StartTaskResponse response;
    stub.StartTask(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker StartTask RPC 失败: " + controller.ErrorText()};
    }
    return {response.status().code(), response.status().message()};
}

RouteCalculationDispatchResult WorkerClient::CalculateTask(const CalculateTaskCommand& command)
{
    brpc::Channel* channel = m_channelPool.GetChannel(command.target.endpoint);
    if (channel == nullptr) {
        return {dcp::v1::OPERATION_CODE_UNAVAILABLE, "无法连接选定的 Worker", {}};
    }

    dcp::v1::WorkerExecutionService_Stub stub(channel);
    brpc::Controller controller;
    dcp::v1::CalculateTaskRequest request;
    request.set_route_key(command.routeKey);
    request.set_payload_json(command.payloadJson);
    request.set_expected_worker_instance_id(command.target.workerInstanceId);
    dcp::v1::CalculateTaskResponse response;
    stub.CalculateTask(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker CalculateTask RPC 失败: " + controller.ErrorText(), {}};
    }

    RouteCalculationDispatchResult result;
    result.code = response.status().code();
    result.message = response.status().message();
    result.result.CopyFrom(response.result());
    return result;
}

RefreshTaskResult WorkerClient::GetTask(const GetTaskCommand& command)
{
    RefreshTaskResult result;
    brpc::Channel* channel = m_channelPool.GetChannel(command.target.endpoint);
    if (channel == nullptr) {
        return result;
    }

    dcp::v1::WorkerExecutionService_Stub stub(channel);
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.getTaskTimeoutMs);
    dcp::v1::GetTaskRequest request;
    request.set_job_id(command.jobId);
    request.set_expected_worker_instance_id(command.target.workerInstanceId);
    dcp::v1::GetTaskResponse response;
    stub.GetTask(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return result;
    }
    result.code = response.status().code();
    result.message = response.status().message();
    if (result.code != dcp::v1::OPERATION_CODE_OK || response.job_id() != command.jobId ||
        response.state() == dcp::v1::JOB_STATE_UNSPECIFIED || response.progress_percent() > 100) {
        return result;
    }

    result.fetched = true;
    result.state = response.state();
    result.progressPercent = response.progress_percent();
    result.result.CopyFrom(response.result());
    result.errorMessage = response.error_message();
    return result;
}

}  // namespace dcp

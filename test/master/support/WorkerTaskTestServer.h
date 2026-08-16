/**
 * @file WorkerTaskTestServer.h
 * @brief 测试用 fake Worker RPC 服务器
 *
 * 提供可配置响应的 WorkerExecutionService 实现，用于 WorkerTaskClient 单元测试。
 */

#ifndef DCP_TEST_MASTER_SUPPORT_WORKER_TASK_TEST_SERVER_H
#define DCP_TEST_MASTER_SUPPORT_WORKER_TASK_TEST_SERVER_H

#include <atomic>
#include <cstdint>
#include <string>

#include <brpc/closure_guard.h>
#include <brpc/server.h>

#include "worker_execution.pb.h"
#include "worker_execution_v2.pb.h"

namespace dcp {
namespace test {

/** @brief 可配置响应的 fake WorkerExecutionService */
class WorkerTaskTestServer final : public dcp::v1::WorkerExecutionService,
                                   public dcp::worker::v2::WorkerExecutionV2Service
{
public:
    void StartTask(google::protobuf::RpcController* controller, const dcp::v1::StartTaskRequest* request,
                   dcp::v1::StartTaskResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        startCallCount.fetch_add(1, std::memory_order_relaxed);
        lastJobId = request->job_id();
        lastRouteKey = request->route_key();
        lastPayloadJson = request->payload_json();
        lastExpectedWorkerInstanceId = request->expected_worker_instance_id();
        response->mutable_status()->set_code(startCode);
        response->mutable_status()->set_message("start-result");
        response->set_failure_reason(startFailureReason);
        if (dropStartResponse.load(std::memory_order_acquire)) {
            controller->SetFailed("模拟 StartTask 响应丢失");
        }
    }

    void CalculateTask(google::protobuf::RpcController*, const dcp::v1::CalculateTaskRequest* request,
                       dcp::v1::CalculateTaskResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        lastRouteKey = request->route_key();
        lastPayloadJson = request->payload_json();
        lastExpectedWorkerInstanceId = request->expected_worker_instance_id();
        response->mutable_status()->set_code(calculateCode);
        response->mutable_status()->set_message("calculate-result");
        response->set_failure_reason(calculateFailureReason);
        (*response->mutable_result()->mutable_fields())["value"].set_string_value("calculated");
    }

    void GetTask(google::protobuf::RpcController*, const dcp::v1::GetTaskRequest* request,
                 dcp::v1::GetTaskResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        lastJobId = request->job_id();
        lastExpectedWorkerInstanceId = request->expected_worker_instance_id();
        response->mutable_status()->set_code(getCode);
        response->mutable_status()->set_message("get-result");
        response->set_failure_reason(getFailureReason);
        response->set_job_id(responseJobId.empty() ? request->job_id() : responseJobId);
        response->set_state(getState);
        response->set_progress_percent(getProgressPercent);
        (*response->mutable_result()->mutable_fields())["value"].set_string_value("done");
        response->set_error_message(getErrorMessage);
    }

    void WorkerProbe(google::protobuf::RpcController*, const dcp::worker::v2::WorkerProbeRequest*,
                     dcp::worker::v2::WorkerProbeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_instance_id("instance-a");
        response->set_capacity(4);
    }

    void Calculate(google::protobuf::RpcController* controller, const dcp::worker::v2::WorkerCalculateRequest* request,
                   dcp::worker::v2::WorkerCalculateResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        calculateV2CallCount.fetch_add(1, std::memory_order_relaxed);
        lastRouteKey = request->route_key();
        lastPayloadJson = request->data();
        response->set_success(calculateV2Success);
        response->set_data(calculateV2Data);
        response->set_message(calculateV2Message);
        if (dropCalculateV2Response.load(std::memory_order_acquire)) {
            controller->SetFailed("模拟 v2 Calculate 响应丢失");
        }
    }

    /** @brief 启动服务器并返回是否成功 */
    bool Start()
    {
        if (m_server.AddService(static_cast<dcp::v1::WorkerExecutionService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) !=
            0) {
            return false;
        }
        if (m_server.AddService(static_cast<dcp::worker::v2::WorkerExecutionV2Service*>(this),
                                brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
            return false;
        }
        brpc::ServerOptions serverOptions;
        serverOptions.idle_timeout_sec = -1;
        return m_server.Start("127.0.0.1:0", &serverOptions) == 0;
    }

    void Stop()
    {
        m_server.Stop(0);
        m_server.Join();
    }

    /** @brief 返回服务器监听地址 */
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }

    // 可配置响应
    dcp::v1::OperationCode startCode = dcp::v1::OPERATION_CODE_OK;
    dcp::v1::OperationCode calculateCode = dcp::v1::OPERATION_CODE_OK;
    dcp::v1::OperationCode getCode = dcp::v1::OPERATION_CODE_OK;
    dcp::v1::WorkerFailureReason startFailureReason = dcp::v1::WORKER_FAILURE_REASON_UNSPECIFIED;
    dcp::v1::WorkerFailureReason calculateFailureReason = dcp::v1::WORKER_FAILURE_REASON_UNSPECIFIED;
    dcp::v1::WorkerFailureReason getFailureReason = dcp::v1::WORKER_FAILURE_REASON_UNSPECIFIED;
    dcp::v1::JobState getState = dcp::v1::JOB_STATE_SUCCEEDED;
    std::uint32_t getProgressPercent = 100;
    std::string getErrorMessage;
    std::string responseJobId;
    std::atomic<bool> dropStartResponse{false};
    std::atomic<std::uint32_t> startCallCount{0};
    bool calculateV2Success = true;
    std::string calculateV2Data = R"({"value":"calculated-v2"})";
    std::string calculateV2Message = "calculate-v2-result";
    std::atomic<bool> dropCalculateV2Response{false};
    std::atomic<std::uint32_t> calculateV2CallCount{0};

    // 最后收到的请求字段
    std::string lastJobId;
    std::string lastRouteKey;
    std::string lastPayloadJson;
    std::string lastExpectedWorkerInstanceId;

private:
    brpc::Server m_server;
};

}  // namespace test
}  // namespace dcp

#endif  // DCP_TEST_MASTER_SUPPORT_WORKER_TASK_TEST_SERVER_H

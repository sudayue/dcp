/**
 * @file RouteWorkerTestServer.h
 * @brief Master HTTP 集成测试使用的最小 WorkerExecutionService
 */

#ifndef DCP_TEST_MASTER_INTEGRATION_ROUTE_WORKER_TEST_SERVER_H
#define DCP_TEST_MASTER_INTEGRATION_ROUTE_WORKER_TEST_SERVER_H

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>

#include "master_control_v2.pb.h"
#include "worker_control.pb.h"
#include "worker_execution.pb.h"
#include "worker_execution_v2.pb.h"

namespace dcp {
namespace test {

/** @brief 提供同步计算、异步接收和事件回报的测试 Worker */
class RouteWorkerTestServer final : public dcp::v1::WorkerExecutionService,
                                    public dcp::worker::v2::WorkerExecutionV2Service
{
public:
    RouteWorkerTestServer(int workerPort, int masterControlPort)
        : m_workerPort(workerPort), m_masterControlPort(masterControlPort)
    {
    }

    ~RouteWorkerTestServer() override { Stop(); }

    bool Start(std::int64_t pluginId = 1)
    {
        brpc::ServiceOptions serviceOptions;
        serviceOptions.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
        if (m_server.AddService(static_cast<dcp::v1::WorkerExecutionService*>(this), serviceOptions) != 0 ||
            m_server.AddService(static_cast<dcp::worker::v2::WorkerExecutionV2Service*>(this), serviceOptions) != 0 ||
            m_server.Start(m_workerPort, nullptr) != 0) {
            return false;
        }

        brpc::Channel channel;
        if (channel.Init("127.0.0.1", m_masterControlPort, nullptr) != 0) {
            return false;
        }
        dcp::master::v2::MasterControlService_Stub v2Stub(&channel);
        dcp::master::v2::RegisterWorkerRequest registerRequest;
        registerRequest.set_endpoint(Endpoint());
        registerRequest.set_instance_id(m_workerInstanceId);
        registerRequest.set_capacity(4);
        dcp::master::v2::RegisterWorkerResponse registerResponse;
        brpc::Controller registerController;
        v2Stub.RegisterWorker(&registerController, &registerRequest, &registerResponse, nullptr);
        if (registerController.Failed() || !registerResponse.success()) {
            return false;
        }

        dcp::master::v2::ReportPluginsRequest reportRequest;
        reportRequest.set_endpoint(Endpoint());
        reportRequest.set_instance_id(m_workerInstanceId);
        auto* reportedPlugin = reportRequest.add_plugins();
        reportedPlugin->set_id(pluginId);
        reportedPlugin->set_type(dcp::common::v2::Plugin::MODEL);
        reportedPlugin->set_name("测试模型");
        dcp::master::v2::ReportPluginsResponse reportResponse;
        brpc::Controller reportController;
        v2Stub.ReportPlugins(&reportController, &reportRequest, &reportResponse, nullptr);
        if (reportController.Failed() || !reportResponse.success()) {
            return false;
        }

        dcp::v1::MasterWorkerControlService_Stub legacyStub(&channel);
        dcp::v1::ReportWorkerSnapshotRequest snapshotRequest;
        snapshotRequest.set_endpoint(Endpoint());
        snapshotRequest.set_worker_instance_id(m_workerInstanceId);
        snapshotRequest.set_revision(1);
        snapshotRequest.set_active_tasks(0);
        snapshotRequest.set_max_tasks(4);
        auto* plugin = snapshotRequest.add_plugins();
        plugin->set_instance_id("test-instance");
        auto* descriptor = plugin->mutable_plugin_descriptor();
        descriptor->set_plugin_id(pluginId);
        descriptor->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
        descriptor->mutable_model()->set_algorithm("test");
        descriptor->mutable_model()->set_model_info_json("{}");
        dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
        brpc::Controller snapshotController;
        legacyStub.ReportWorkerSnapshot(&snapshotController, &snapshotRequest, &snapshotResponse, nullptr);
        return !snapshotController.Failed() && snapshotResponse.status().code() == dcp::v1::OPERATION_CODE_OK;
    }

    void Stop()
    {
        m_server.Stop(0);
        m_server.Join();
    }

    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_workerPort); }

    std::string LastRouteKey() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_lastRouteKey;
    }

    std::string LastPayloadJson() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_lastPayloadJson;
    }

    /** @brief 阻塞后续 v2 Calculate，供异步队列边界测试建立确定性时序 */
    void BlockCalculate()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_blockCalculate = true;
        m_calculateEntered = false;
    }

    /** @brief 等待至少一个 v2 Calculate 进入阻塞点 */
    bool WaitForCalculate(std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_calculateCondition.wait_for(lock, timeout, [this]() { return m_calculateEntered; });
    }

    /** @brief 解除所有被测试阻塞的 v2 Calculate */
    void ReleaseCalculate()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_blockCalculate = false;
        }
        m_calculateCondition.notify_all();
    }

    void StartTask(google::protobuf::RpcController*, const dcp::v1::StartTaskRequest* request,
                   dcp::v1::StartTaskResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        Capture(request->route_key(), request->payload_json());
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->mutable_status()->set_message("任务已接受");
        ReportSucceeded(*request);
    }

    void GetTask(google::protobuf::RpcController*, const dcp::v1::GetTaskRequest*, dcp::v1::GetTaskResponse* response,
                 google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_NOT_FOUND);
        response->mutable_status()->set_message("测试 Worker 不保存任务");
    }

    void CalculateTask(google::protobuf::RpcController*, const dcp::v1::CalculateTaskRequest* request,
                       dcp::v1::CalculateTaskResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        Capture(request->route_key(), request->payload_json());
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->mutable_status()->set_message("计算成功");
        (*response->mutable_result()->mutable_fields())["accepted"].set_bool_value(true);
    }

    void WorkerProbe(google::protobuf::RpcController*, const dcp::worker::v2::WorkerProbeRequest*,
                     dcp::worker::v2::WorkerProbeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_instance_id(m_workerInstanceId);
        response->set_capacity(4);
    }

    void Calculate(google::protobuf::RpcController*, const dcp::worker::v2::WorkerCalculateRequest* request,
                   dcp::worker::v2::WorkerCalculateResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        Capture(request->route_key(), request->data());
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_calculateEntered = true;
            m_calculateCondition.notify_all();
            m_calculateCondition.wait(lock, [this]() { return !m_blockCalculate; });
        }
        response->set_success(true);
        response->set_data(R"({"accepted":true})");
        response->set_message("计算成功");
    }

private:
    void Capture(const std::string& routeKey, const std::string& payloadJson)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_lastRouteKey = routeKey;
        m_lastPayloadJson = payloadJson;
    }

    void ReportSucceeded(const dcp::v1::StartTaskRequest& request)
    {
        brpc::Channel channel;
        if (channel.Init("127.0.0.1", m_masterControlPort, nullptr) != 0) {
            return;
        }
        dcp::v1::MasterWorkerControlService_Stub stub(&channel);
        dcp::v1::ReportJobEventRequest event;
        event.set_endpoint(Endpoint());
        event.set_worker_instance_id(m_workerInstanceId);
        event.set_job_id(request.job_id());
        event.set_event_revision(1);
        event.set_state(dcp::v1::JOB_STATE_SUCCEEDED);
        event.set_progress_percent(100);
        (*event.mutable_result()->mutable_fields())["accepted"].set_bool_value(true);
        dcp::v1::ReportJobEventResponse response;
        brpc::Controller controller;
        stub.ReportJobEvent(&controller, &event, &response, nullptr);
    }

    int m_workerPort;
    int m_masterControlPort;
    const std::string m_workerInstanceId = "test-worker-instance";
    mutable std::mutex m_mutex;
    std::condition_variable m_calculateCondition;
    bool m_blockCalculate = false;
    bool m_calculateEntered = false;
    std::string m_lastRouteKey;
    std::string m_lastPayloadJson;
    brpc::Server m_server;
};

}  // namespace test
}  // namespace dcp

#endif  // DCP_TEST_MASTER_INTEGRATION_ROUTE_WORKER_TEST_SERVER_H

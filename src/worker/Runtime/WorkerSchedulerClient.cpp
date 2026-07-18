/**
 * @file WorkerSchedulerClient.cpp
 * @brief Worker 调度客户端实现
 *
 * 通过 brpc Channel + MasterHttpService_Stub 与 Master 通信，
 * 启用熔断器、重试、健康检查等高可用特性。
 */

#include "WorkerSchedulerClient.h"

#include <memory>

#include <brpc/controller.h>

#include "Job/JobModel.h"
#include "Log/Log.h"
#include "Runtime/RuntimeDefaults.h"

namespace dcp {
namespace {

constexpr int kMasterConnectTimeoutMs = 1000;
constexpr int kMasterRpcTimeoutMs = 3000;
constexpr int kMasterMaxRetry = 3;
constexpr int kMasterHealthCheckTimeoutMs = 500;
constexpr char kMasterHealthCheckPath[] = "/health";

}  // namespace

WorkerSchedulerClient::WorkerSchedulerClient() {}

/**
 * @brief 初始化客户端
 *
 * 配置 baidu_std 协议通道并创建 RPC Stub。
 * 启用熔断器、重试、健康检查等高可用特性。
 *
 * @param masterControlAddress Master 地址（如 "127.0.0.1:8710"）
 * @return true 初始化成功
 */
bool WorkerSchedulerClient::Init(const std::string& masterControlAddress)
{
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.timeout_ms = kMasterRpcTimeoutMs;
    options.connect_timeout_ms = kMasterConnectTimeoutMs;
    options.enable_circuit_breaker = true;
    options.max_retry = kMasterMaxRetry;
    options.hc_option.health_check_path = kMasterHealthCheckPath;
    options.hc_option.health_check_timeout_ms = kMasterHealthCheckTimeoutMs;

    if (m_channel.Init(masterControlAddress.c_str(), &options) != 0) {
        ERRLOG("无法初始化到 Master 控制端的 brpc Channel：%s", masterControlAddress.c_str());
        return false;
    }

    m_stub = std::make_unique<dcp::v1::MasterWorkerControlService_Stub>(&m_channel);

    INFOLOG("Initialized: master=%s", masterControlAddress.c_str());
    return true;
}

void WorkerSchedulerClient::RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                                           dcp::v1::RegisterWorkerResponse* response)
{
    CallRpc(&dcp::v1::MasterWorkerControlService_Stub::RegisterWorker, request, response);
}

void WorkerSchedulerClient::UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                             dcp::v1::UnregisterWorkerResponse* response)
{
    CallRpc(&dcp::v1::MasterWorkerControlService_Stub::UnregisterWorker, request, response);
}

void WorkerSchedulerClient::ReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                                                 dcp::v1::ReportWorkerSnapshotResponse* response)
{
    if (!m_stub) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("scheduler client not initialized");
        return;
    }
    brpc::Controller controller;
    m_stub->ReportWorkerSnapshot(&controller, &request, response, nullptr);
    if (controller.Failed()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message(controller.ErrorText());
    }
}

void WorkerSchedulerClient::ReportJobEvent(const dcp::v1::ReportJobEventRequest& request,
                                           dcp::v1::ReportJobEventResponse* response)
{
    if (!m_stub) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("scheduler client not initialized");
        return;
    }
    brpc::Controller controller;
    m_stub->ReportJobEvent(&controller, &request, response, nullptr);
    if (controller.Failed()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message(controller.ErrorText());
    }
}

}  // namespace dcp

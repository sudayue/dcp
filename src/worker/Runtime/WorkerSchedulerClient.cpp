/**
 * @file WorkerSchedulerClient.cpp
 * @brief Worker 调度客户端实现
 *
 * 通过 brpc Channel + MasterHttpService_Stub 与 Master 通信，
 * 启用熔断器、重试、健康检查等高可用特性。
 */

#include "WorkerSchedulerClient.h"

#include <memory>
#include "Config/AppConfig.h"
#include "Log/Log.h"
#include "Security/PluginRequestAuth.h"

#include <brpc/controller.h>
#include "Job/JobModel.h"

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
 * @param masterAddress Master 地址（如 "127.0.0.1:8710"）
 * @return true 初始化成功
 */
bool WorkerSchedulerClient::Init(const std::string& masterAddress, std::string controlPlaneSecret)
{
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.timeout_ms = kMasterRpcTimeoutMs;
    options.connect_timeout_ms = kMasterConnectTimeoutMs;
    options.enable_circuit_breaker = true;
    options.max_retry = kMasterMaxRetry;
    options.hc_option.health_check_path = kMasterHealthCheckPath;
    options.hc_option.health_check_timeout_ms = kMasterHealthCheckTimeoutMs;

    if (m_channel.Init(masterAddress.c_str(), &options) != 0) {
        ERRLOG("Failed to init brpc channel to %s", masterAddress.c_str());
        return false;
    }

    m_stub = std::make_unique<dcp::v1::MasterHttpService_Stub>(&m_channel);
    m_controlPlaneSecret = std::move(controlPlaneSecret);

    INFOLOG("Initialized: master=%s", masterAddress.c_str());
    return true;
}

void WorkerSchedulerClient::RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                                           dcp::v1::RegisterWorkerResponse* response)
{
    dcp::v1::RegisterWorkerRequest signedRequest(request);
    SignControlPlaneRequest(m_controlPlaneSecret, &signedRequest);
    CallRpc(&dcp::v1::MasterHttpService_Stub::RegisterWorker, signedRequest, response);
}

void WorkerSchedulerClient::UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                             dcp::v1::UnregisterWorkerResponse* response)
{
    dcp::v1::UnregisterWorkerRequest signedRequest(request);
    SignControlPlaneRequest(m_controlPlaneSecret, &signedRequest);
    CallRpc(&dcp::v1::MasterHttpService_Stub::UnregisterWorker, signedRequest, response);
}

void WorkerSchedulerClient::UpdateWorkerAlgorithms(const dcp::v1::UpdateWorkerAlgorithmsRequest& request,
                                                   dcp::v1::UpdateWorkerAlgorithmsResponse* response)
{
    dcp::v1::UpdateWorkerAlgorithmsRequest signedRequest(request);
    SignControlPlaneRequest(m_controlPlaneSecret, &signedRequest);
    CallRpc(&dcp::v1::MasterHttpService_Stub::UpdateWorkerAlgorithms, signedRequest, response);
}

void WorkerSchedulerClient::ReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                                                 dcp::v1::ReportWorkerSnapshotResponse* response)
{
    dcp::v1::ReportWorkerSnapshotRequest signedRequest(request);
    SignControlPlaneRequest(m_controlPlaneSecret, &signedRequest);
    CallRpc(&dcp::v1::MasterHttpService_Stub::ReportWorkerSnapshot, signedRequest, response);
}

}  // namespace dcp

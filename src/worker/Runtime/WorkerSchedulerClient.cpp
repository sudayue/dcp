/**
 * @file WorkerSchedulerClient.cpp
 * @brief Worker 调度客户端实现
 *
 * 通过 brpc Channel + MasterHttpService_Stub 与 Master 通信，
 * 启用熔断器、重试、健康检查等高可用特性。
 */

#include "WorkerSchedulerClient.h"

#include <algorithm>
#include <memory>
#include <utility>

#include <brpc/controller.h>

#include "Log/Log.h"

namespace dcp {
namespace {

constexpr char kMasterHealthCheckPath[] = "/health";
constexpr char kBrpcProtocol[] = "baidu_std";

}  // namespace

WorkerSchedulerClient::WorkerSchedulerClient(WorkerSchedulerClientOptions options) : m_options(std::move(options))
{
    m_options.connectTimeoutMs = std::max(1, m_options.connectTimeoutMs);
    m_options.rpcTimeoutMs = std::max(1, m_options.rpcTimeoutMs);
    m_options.maxRetry = std::max(0, m_options.maxRetry);
    m_options.healthCheckTimeoutMs = std::max(1, m_options.healthCheckTimeoutMs);
}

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
    options.timeout_ms = m_options.rpcTimeoutMs;
    options.connect_timeout_ms = m_options.connectTimeoutMs;
    options.enable_circuit_breaker = true;
    options.max_retry = m_options.maxRetry;
    options.hc_option.health_check_path = kMasterHealthCheckPath;
    options.hc_option.health_check_timeout_ms = m_options.healthCheckTimeoutMs;

    if (m_channel.Init(masterControlAddress.c_str(), &options) != 0) {
        ERRLOG("无法初始化到 Master 控制端的 brpc Channel：%s", masterControlAddress.c_str());
        return false;
    }

    m_stub = std::make_unique<dcp::v1::MasterWorkerControlService_Stub>(&m_channel);

    INFOLOG("Initialized: master=%s", masterControlAddress.c_str());
    return true;
}

SchedulerRpcResult WorkerSchedulerClient::RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                                                         dcp::v1::RegisterWorkerResponse* response)
{
    const bool transported = CallRpc(&dcp::v1::MasterWorkerControlService_Stub::RegisterWorker, request, response);
    return {transported, response->code(), response->message()};
}

SchedulerRpcResult WorkerSchedulerClient::UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                                           dcp::v1::UnregisterWorkerResponse* response)
{
    const bool transported = CallRpc(&dcp::v1::MasterWorkerControlService_Stub::UnregisterWorker, request, response);
    return {transported, response->code(), response->message()};
}

SchedulerRpcResult WorkerSchedulerClient::ReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                                                               dcp::v1::ReportWorkerSnapshotResponse* response)
{
    if (!m_stub) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("调度客户端未初始化");
        return {false, static_cast<int>(response->status().code()), response->status().message()};
    }
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.rpcTimeoutMs);
    m_stub->ReportWorkerSnapshot(&controller, &request, response, nullptr);
    if (controller.Failed()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("Worker 快照上报 RPC 失败：" + controller.ErrorText());
    }
    return {!controller.Failed(), static_cast<int>(response->status().code()), response->status().message()};
}

SchedulerRpcResult WorkerSchedulerClient::ReportJobEvent(const dcp::v1::ReportJobEventRequest& request,
                                                         dcp::v1::ReportJobEventResponse* response, int timeoutMs)
{
    if (!m_stub) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("调度客户端未初始化");
        return {false, static_cast<int>(response->status().code()), response->status().message()};
    }
    brpc::Controller controller;
    controller.set_timeout_ms(timeoutMs > 0 ? timeoutMs : m_options.rpcTimeoutMs);
    m_stub->ReportJobEvent(&controller, &request, response, nullptr);
    if (controller.Failed()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("Worker 任务事件上报 RPC 失败：" + controller.ErrorText());
    }
    return {!controller.Failed(), static_cast<int>(response->status().code()), response->status().message()};
}

}  // namespace dcp

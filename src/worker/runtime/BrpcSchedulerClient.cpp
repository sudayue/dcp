/**
 * @file BrpcSchedulerClient.cpp
 * @brief 基于 brpc 的调度客户端实现文件
 *
 * R1.2: 直接使用 protobuf 类型，消除双重模型转换
 */

#include "runtime/BrpcSchedulerClient.h"

#include "brpc/controller.h"
#include "error/ErrorCode.h"

namespace dcp {

BrpcSchedulerClient::BrpcSchedulerClient() : m_lastHeartbeatIntervalSec(5) {}

bool BrpcSchedulerClient::Init(const std::string& managerAddress) {
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.timeout_ms = 3000;
    options.connect_timeout_ms = 1000;

    // ==================== 高可用配置 ====================

    // 启用熔断器：Manager 故障时自动隔离
    options.enable_circuit_breaker = true;

    // 增加重试次数：提升注册/心跳成功率
    options.max_retry = 3;

    // 配置健康检查：通过 brpc 内置 /health 接口
    options.hc_option.health_check_path = "/health";
    options.hc_option.health_check_timeout_ms = 500;

    if (m_channel.Init(managerAddress.c_str(), &options) != 0) {
        return false;
    }

    m_stub.reset(new dcp::v1::SchedulerService_Stub(&m_channel));

    LOG(INFO) << "BrpcSchedulerClient initialized: manager=" << managerAddress
              << ", circuit_breaker=enabled"
              << ", max_retry=3"
              << ", health_check=/health";
    return true;
}

uint32_t BrpcSchedulerClient::LastHeartbeatIntervalSec() const {
    return m_lastHeartbeatIntervalSec;
}

void BrpcSchedulerClient::RegisterWorker(
    const dcp::v1::RegisterWorkerRequest& request,
    dcp::v1::RegisterWorkerResponse* response) {

    if (!m_stub) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message("scheduler client not initialized");
        return;
    }

    brpc::Controller cntl;
    m_stub->RegisterWorker(&cntl, &request, response, nullptr);

    if (cntl.Failed()) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message(cntl.ErrorText());
    }
}

void BrpcSchedulerClient::Heartbeat(
    const dcp::v1::HeartbeatRequest& request,
    dcp::v1::HeartbeatResponse* response) {

    if (!m_stub) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message("scheduler client not initialized");
        return;
    }

    brpc::Controller cntl;
    m_stub->Heartbeat(&cntl, &request, response, nullptr);

    if (cntl.Failed()) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message(cntl.ErrorText());
    }
}

void BrpcSchedulerClient::UnregisterWorker(
    const dcp::v1::UnregisterWorkerRequest& request,
    dcp::v1::UnregisterWorkerResponse* response) {

    if (!m_stub) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message("scheduler client not initialized");
        return;
    }

    brpc::Controller cntl;
    m_stub->UnregisterWorker(&cntl, &request, response, nullptr);

    if (cntl.Failed()) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message(cntl.ErrorText());
    }
}

void BrpcSchedulerClient::ReportTaskResult(
    const dcp::v1::ReportResultRequest& request,
    dcp::v1::ReportResultResponse* response) {

    if (!m_stub) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message("scheduler client not initialized");
        return;
    }

    brpc::Controller cntl;
    m_stub->ReportResult(&cntl, &request, response, nullptr);

    if (cntl.Failed()) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message(cntl.ErrorText());
    }
}

}  // namespace dcp

/**
 * @file BrpcSchedulerClient.cpp
 * @brief 基于 brpc 的调度客户端实现文件
 *
 * R1.2: 直接使用 protobuf 类型，消除双重模型转换
 *
 * @section impl 实现要点
 *
 * - 使用 brpc::Channel 进行 RPC 通信
 * - 启用熔断器、重试、健康检查等高可用特性
 * - 所有 RPC 方法均为同步调用，阻塞当前线程
 */

#include "runtime/BrpcSchedulerClient.h"

#include <brpc/controller.h>
#include "error/ErrorCode.h"

namespace dcp {

/**
 * @brief 构造函数实现
 *
 * 初始化心跳间隔为 5 秒默认值。
 */
BrpcSchedulerClient::BrpcSchedulerClient() : m_lastHeartbeatIntervalSec(5) {}

/**
 * @brief 初始化客户端
 *
 * 初始化流程：
 * 1. 配置 brpc Channel 选项（协议、超时、高可用）
 * 2. 初始化 Channel 连接到 Master
 * 3. 创建 RPC Stub
 *
 * @param masterAddress Master 地址（如 "127.0.0.1:8710"）
 * @return true 初始化成功
 * @return false 初始化失败（地址解析错误、连接失败等）
 */
bool BrpcSchedulerClient::Init(const std::string& masterAddress) {
    // ==================== 基础配置 ====================
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";       // 使用百度标准协议
    options.timeout_ms = 3000;            // 请求超时 3 秒
    options.connect_timeout_ms = 1000;    // 连接超时 1 秒

    // ==================== 高可用配置 ====================

    // 启用熔断器：Master 故障时自动隔离，防止雪崩效应
    // 当连续失败次数达到阈值时，熔断器打开，快速失败
    options.enable_circuit_breaker = true;

    // 增加重试次数：提升注册/心跳成功率
    // brpc 会自动重试到不同的服务器（如果有多个）
    options.max_retry = 3;

    // 配置健康检查：通过 brpc 内置 /health 接口
    // 定期检测 Master 存活状态，自动摘除不健康节点
    options.hc_option.health_check_path = "/health";
    options.hc_option.health_check_timeout_ms = 500;

    // 初始化 Channel，连接到 Master
    if (m_channel.Init(masterAddress.c_str(), &options) != 0) {
        LOG(ERROR) << "Failed to init brpc channel to " << masterAddress;
        return false;
    }

    // 创建 RPC Stub，用于调用 Master 的服务
    m_stub = std::make_unique<dcp::v1::MasterHttpService_Stub>(&m_channel);

    LOG(INFO) << "BrpcSchedulerClient initialized: master=" << masterAddress
              << ", circuit_breaker=enabled, max_retry=3, health_check=/health";
    return true;
}

/**
 * @brief 获取最后心跳间隔
 *
 * @return uint32_t 心跳间隔（秒）
 */
uint32_t BrpcSchedulerClient::LastHeartbeatIntervalSec() const {
    return m_lastHeartbeatIntervalSec;
}

/**
 * @brief 注册 Worker 到 Master
 *
 * RPC 调用流程：
 * 1. 检查 Stub 是否已初始化
 * 2. 创建 brpc::Controller 管理 RPC 上下文
 * 3. 调用 Stub 的 RegisterWorker 方法
 * 4. 检查 RPC 是否失败，设置错误响应
 *
 * @param request 注册请求
 * @param response 注册响应
 *
 * @note 该方法为同步阻塞调用
 */
void BrpcSchedulerClient::RegisterWorker(
    const dcp::v1::RegisterWorkerRequest& request,
    dcp::v1::RegisterWorkerResponse* response) {

    // 检查 Stub 是否已初始化
    if (!m_stub) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message("scheduler client not initialized");
        return;
    }

    // 创建 Controller，管理本次 RPC 调用的上下文
    brpc::Controller cntl;

    // 发起 RPC 调用
    m_stub->RegisterWorker(&cntl, &request, response, nullptr);

    // 处理 RPC 调用失败的情况
    if (cntl.Failed()) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message(cntl.ErrorText());
    }
}

/**
 * @brief 发送心跳到 Master
 *
 * RPC 调用流程：
 * 1. 检查 Stub 是否已初始化
 * 2. 创建 brpc::Controller 管理 RPC 上下文
 * 3. 调用 Stub 的 Heartbeat 方法
 * 4. 检查 RPC 是否失败，设置错误响应
 *
 * @param request 心跳请求
 * @param response 心跳响应
 *
 * @note 该方法为同步阻塞调用
 * @note 返回 kNotFound (1002) 表示 Worker 需重新注册
 */
void BrpcSchedulerClient::Heartbeat(
    const dcp::v1::HeartbeatRequest& request,
    dcp::v1::HeartbeatResponse* response) {

    // 检查 Stub 是否已初始化
    if (!m_stub) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message("scheduler client not initialized");
        return;
    }

    // 创建 Controller，管理本次 RPC 调用的上下文
    brpc::Controller cntl;

    // 发起 RPC 调用
    m_stub->Heartbeat(&cntl, &request, response, nullptr);

    // 处理 RPC 调用失败的情况
    if (cntl.Failed()) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message(cntl.ErrorText());
    }
}

/**
 * @brief 从 Master 注销 Worker
 *
 * RPC 调用流程：
 * 1. 检查 Stub 是否已初始化
 * 2. 创建 brpc::Controller 管理 RPC 上下文
 * 3. 调用 Stub 的 UnregisterWorker 方法
 * 4. 检查 RPC 是否失败，设置错误响应
 *
 * @param request 注销请求
 * @param response 注销响应
 *
 * @note 该方法为同步阻塞调用
 */
void BrpcSchedulerClient::UnregisterWorker(
    const dcp::v1::UnregisterWorkerRequest& request,
    dcp::v1::UnregisterWorkerResponse* response) {

    // 检查 Stub 是否已初始化
    if (!m_stub) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message("scheduler client not initialized");
        return;
    }

    // 创建 Controller，管理本次 RPC 调用的上下文
    brpc::Controller cntl;

    // 发起 RPC 调用
    m_stub->UnregisterWorker(&cntl, &request, response, nullptr);

    // 处理 RPC 调用失败的情况
    if (cntl.Failed()) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message(cntl.ErrorText());
    }
}


}  // namespace dcp

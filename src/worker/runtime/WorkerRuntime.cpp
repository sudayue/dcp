/**
 * @file WorkerRuntime.cpp
 * @brief Worker 运行时核心实现文件
 *
 * 实现 Worker 节点与 Master 的通信协调逻辑，包括注册、心跳、注销三大核心功能。
 */

#include "runtime/WorkerRuntime.h"

#include "butil/logging.h"

namespace dcp {

/**
 * @brief 构造函数实现
 *
 * 初始化成员变量，记录创建日志。
 * 注意：version 和 bellhopAdapter 参数当前未使用，为预留扩展点。
 */
WorkerRuntime::WorkerRuntime(const std::string& endpoint,
                             const std::string& version,
                             WorkerSchedulerApi* schedulerApi,
                             const BellhopAdapter& bellhopAdapter)
    : m_endpoint(endpoint),
      m_schedulerApi(schedulerApi),
      m_stopped(false) {
    // 预留参数，未来用于版本兼容性检查和任务执行
    (void)version;
    (void)bellhopAdapter;
    LOG(INFO) << "WorkerRuntime created: endpoint=" << endpoint;
}

/**
 * @brief 析构函数实现
 *
 * 析构时自动调用 Stop()，确保运行时优雅停止。
 */
WorkerRuntime::~WorkerRuntime() {
    Stop();
}

/**
 * @brief 停止运行时
 *
 * 使用 memory_order_release 语义设置停止标志，确保其他线程能正确观察到状态变化。
 * 该方法幂等，多次调用无副作用。
 */
void WorkerRuntime::Stop() {
    m_stopped.store(true, std::memory_order_release);
    LOG(INFO) << "WorkerRuntime stopped";
}

/**
 * @brief 向 Master 注册 Worker
 *
 * 注册流程：
 * 1. 构造 RegisterWorkerRequest，设置 Worker 端点地址
 * 2. 调用 schedulerApi 发送 RPC 请求
 * 3. 从响应中提取错误码和消息返回
 *
 * @note 注册成功后，Master 将开始向该 Worker 分配任务
 */
SimpleError WorkerRuntime::Register() {
    // 构造注册请求，设置 Worker 的监听地址
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint(m_endpoint);

    // 发送注册 RPC 请求
    dcp::v1::RegisterWorkerResponse response;
    m_schedulerApi->RegisterWorker(request, &response);

    // 提取响应结果
    SimpleError error;
    error.code = response.code();
    error.message = response.message();
    return error;
}

/**
 * @brief 发送心跳到 Master
 *
 * 心跳流程：
 * 1. 构造 HeartbeatRequest，设置 Worker 端点地址
 * 2. 调用 schedulerApi 发送 RPC 请求
 * 3. 从响应中提取错误码和消息返回
 *
 * @note 返回 kNotFound (1002) 表示 Worker 在 Master 侧已不存在，需要重新注册
 */
SimpleError WorkerRuntime::SendHeartbeat() {
    // 构造心跳请求，设置 Worker 的监听地址
    dcp::v1::HeartbeatRequest request;
    request.set_endpoint(m_endpoint);

    // 发送心跳 RPC 请求
    dcp::v1::HeartbeatResponse response;
    m_schedulerApi->Heartbeat(request, &response);

    // 提取响应结果
    SimpleError error;
    error.code = response.code();
    error.message = response.message();
    return error;
}

/**
 * @brief 从 Master 注销 Worker
 *
 * 注销流程：
 * 1. 构造 UnregisterWorkerRequest，设置 Worker 端点地址
 * 2. 调用 schedulerApi 发送 RPC 请求
 * 3. 从响应中提取错误码和消息返回
 *
 * @note 注销后 Master 将不再向该 Worker 分配新任务
 */
SimpleError WorkerRuntime::Unregister() {
    // 构造注销请求，设置 Worker 的监听地址
    dcp::v1::UnregisterWorkerRequest request;
    request.set_endpoint(m_endpoint);

    // 发送注销 RPC 请求
    dcp::v1::UnregisterWorkerResponse response;
    m_schedulerApi->UnregisterWorker(request, &response);

    // 提取响应结果
    SimpleError error;
    error.code = response.code();
    error.message = response.message();
    return error;
}

}  // namespace dcp

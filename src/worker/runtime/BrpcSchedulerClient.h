/**
 * @file BrpcSchedulerClient.h
 * @brief 基于 brpc 的调度客户端头文件
 *
 * Worker 通过本客户端与 Manager 进行 RPC 通信，直接使用 protobuf 类型。
 *
 * @see dcp::WorkerSchedulerApi
 * @see dcp::v1::ManagerHttpService
 */

#ifndef DCP_WORKER_RUNTIME_BRPC_SCHEDULER_CLIENT_H
#define DCP_WORKER_RUNTIME_BRPC_SCHEDULER_CLIENT_H

#include <cstdint>
#include <memory>
#include <string>

#include "brpc/channel.h"
#include "ManagerHttp.pb.h"
#include "service/SchedulerServiceModel.h"

namespace dcp {

/**
 * @class BrpcSchedulerClient
 * @brief 基于 brpc 的调度客户端
 *
 * 实现 WorkerSchedulerApi 接口，通过 baidu_std RPC 与 Manager 的 ManagerHttpService 通信。
 */
class BrpcSchedulerClient : public WorkerSchedulerApi {
public:
    /**
     * @brief 构造函数
     */
    BrpcSchedulerClient();

    /**
     * @brief 初始化客户端
     * @param managerAddress Manager 地址（如 "127.0.0.1:8710"）
     * @return 是否成功
     */
    bool Init(const std::string& managerAddress);

    /**
     * @brief 获取最后注册时的心跳间隔（秒）
     */
    uint32_t LastHeartbeatIntervalSec() const;

    // WorkerSchedulerApi 接口实现

    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response) override;

    void Heartbeat(const dcp::v1::HeartbeatRequest& request,
                   dcp::v1::HeartbeatResponse* response) override;

    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response) override;

    void ReportTaskResult(const dcp::v1::ReportResultRequest& request,
                          dcp::v1::ReportResultResponse* response) override;

private:
    brpc::Channel m_channel;                            ///< brpc 通道
    std::unique_ptr<dcp::v1::ManagerHttpService_Stub> m_stub;  ///< RPC Stub
    uint32_t m_lastHeartbeatIntervalSec;                ///< 最后心跳间隔（秒）
};

}  // namespace dcp

#endif  // DCP_WORKER_RUNTIME_BRPC_SCHEDULER_CLIENT_H

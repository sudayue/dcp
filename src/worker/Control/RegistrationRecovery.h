/**
 * @file RegistrationRecovery.h
 * @brief Worker 快照未登记后的条件注册恢复
 */

#ifndef DCP_WORKER_CONTROL_REGISTRATION_RECOVERY_H
#define DCP_WORKER_CONTROL_REGISTRATION_RECOVERY_H

#include <functional>
#include <string>

#include "worker_control.pb.h"

namespace dcp {

enum class RegistrationRecoveryStatus
{
    kNotRequired,
    kRecovered,
    kEndpointOccupied,
    kSessionConflict,
    kInvalidSnapshot,
    kFailed,
};

struct RegistrationRecoveryResult
{
    RegistrationRecoveryStatus status = RegistrationRecoveryStatus::kNotRequired;
    std::string masterEpoch;
    bool snapshotReplayed = false;
};

using RegisterWorkerFunction =
    std::function<void(const dcp::v1::RegisterWorkerRequest&, dcp::v1::RegisterWorkerResponse*)>;
using ReportWorkerSnapshotFunction =
    std::function<void(const dcp::v1::ReportWorkerSnapshotRequest&, dcp::v1::ReportWorkerSnapshotResponse*)>;
using ReporterStopRequestedFunction = std::function<bool()>;

/**
 * @brief 快照返回 NOT_FOUND 时以 only-if-absent 语义恢复当前 Worker 会话
 * @param snapshotResponse 最近一次快照响应
 * @param endpoint 当前 Worker endpoint
 * @param workerInstanceId 当前 Worker 实例 ID
 * @param registerWorker 注册 RPC Adapter
 * @return 恢复结果及成功确认的 Master epoch
 */
RegistrationRecoveryResult RecoverRegistration(const dcp::v1::ReportWorkerSnapshotResponse& snapshotResponse,
                                               const std::string& endpoint, const std::string& workerInstanceId,
                                               const RegisterWorkerFunction& registerWorker);

/**
 * @brief 在 NOT_FOUND 后条件注册，并立即重放同一份完整快照
 * @param snapshotRequest 首次上报时捕获的完整快照请求
 * @param snapshotResponse 首次上报响应
 * @param endpoint 当前 Worker endpoint
 * @param workerInstanceId 当前 Worker 实例 ID
 * @param registerWorker 注册 RPC Adapter
 * @param reportSnapshot 快照 RPC Adapter
 * @param stopRequested Reporter 停止请求查询函数
 * @param replayResponse 成功发起重放时接收响应
 * @return 注册恢复状态、Master epoch 和是否实际重放
 */
RegistrationRecoveryResult RecoverRegistrationAndReplay(const dcp::v1::ReportWorkerSnapshotRequest& snapshotRequest,
                                                        const dcp::v1::ReportWorkerSnapshotResponse& snapshotResponse,
                                                        const std::string& endpoint,
                                                        const std::string& workerInstanceId,
                                                        const RegisterWorkerFunction& registerWorker,
                                                        const ReportWorkerSnapshotFunction& reportSnapshot,
                                                        const ReporterStopRequestedFunction& stopRequested,
                                                        dcp::v1::ReportWorkerSnapshotResponse* replayResponse);

}  // namespace dcp

#endif  // DCP_WORKER_CONTROL_REGISTRATION_RECOVERY_H

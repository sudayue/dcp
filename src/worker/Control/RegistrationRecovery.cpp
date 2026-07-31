/**
 * @file RegistrationRecovery.cpp
 * @brief Worker 条件注册恢复实现
 */

#include "RegistrationRecovery.h"

namespace dcp {

RegistrationRecoveryResult RecoverRegistration(const dcp::v1::ReportWorkerSnapshotResponse& snapshotResponse,
                                               const std::string& endpoint, const std::string& workerInstanceId,
                                               const RegisterWorkerFunction& registerWorker)
{
    if (snapshotResponse.status().code() == dcp::v1::OPERATION_CODE_ALREADY_EXISTS) {
        return {RegistrationRecoveryStatus::kSessionConflict, {}};
    }
    if (snapshotResponse.status().code() == dcp::v1::OPERATION_CODE_INVALID_ARGUMENT) {
        return {RegistrationRecoveryStatus::kInvalidSnapshot, {}};
    }
    if (snapshotResponse.status().code() != dcp::v1::OPERATION_CODE_NOT_FOUND) {
        return {};
    }
    if (endpoint.empty() || workerInstanceId.empty() || !registerWorker) {
        return {RegistrationRecoveryStatus::kFailed, {}};
    }

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint(endpoint);
    request.set_worker_instance_id(workerInstanceId);
    request.set_only_if_absent(true);
    dcp::v1::RegisterWorkerResponse response;
    registerWorker(request, &response);

    if (response.disposition() == dcp::v1::REGISTER_WORKER_DISPOSITION_ENDPOINT_OCCUPIED) {
        return {RegistrationRecoveryStatus::kEndpointOccupied, {}};
    }
    if (response.code() == 0 && response.disposition() == dcp::v1::REGISTER_WORKER_DISPOSITION_ACCEPTED) {
        const std::string masterEpoch =
            response.master_epoch().empty() ? snapshotResponse.master_epoch() : response.master_epoch();
        return {RegistrationRecoveryStatus::kRecovered, masterEpoch};
    }
    return {RegistrationRecoveryStatus::kFailed, {}};
}

RegistrationRecoveryResult RecoverRegistrationAndReplay(const dcp::v1::ReportWorkerSnapshotRequest& snapshotRequest,
                                                        const dcp::v1::ReportWorkerSnapshotResponse& snapshotResponse,
                                                        const std::string& endpoint,
                                                        const std::string& workerInstanceId,
                                                        const RegisterWorkerFunction& registerWorker,
                                                        const ReportWorkerSnapshotFunction& reportSnapshot,
                                                        const ReporterStopRequestedFunction& stopRequested,
                                                        dcp::v1::ReportWorkerSnapshotResponse* replayResponse)
{
    const auto isStopping = [&stopRequested]() { return stopRequested && stopRequested(); };
    if (isStopping()) {
        return {RegistrationRecoveryStatus::kFailed, {}, false};
    }

    const RegistrationRecoveryResult recovery =
        RecoverRegistration(snapshotResponse, endpoint, workerInstanceId,
                            [&registerWorker, &isStopping](const dcp::v1::RegisterWorkerRequest& request,
                                                           dcp::v1::RegisterWorkerResponse* response) {
                                if (!isStopping()) {
                                    registerWorker(request, response);
                                }
                            });
    if (recovery.status != RegistrationRecoveryStatus::kRecovered || isStopping() || !reportSnapshot ||
        replayResponse == nullptr) {
        return recovery;
    }

    reportSnapshot(snapshotRequest, replayResponse);
    RegistrationRecoveryResult replayedRecovery = recovery;
    replayedRecovery.snapshotReplayed = true;
    return replayedRecovery;
}

}  // namespace dcp

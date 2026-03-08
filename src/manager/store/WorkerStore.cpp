/**
 * @file WorkerStore.cpp
 * @brief Worker 内存存储实现
 */

#include "store/WorkerStore.h"

#include <butil/logging.h>

#include "error/ErrorCode.h"

namespace dcp {

WorkerStore::WorkerStore(const std::function<uint64_t()>& nowMsProvider)
    : m_nowMsProvider(nowMsProvider) {}

void WorkerStore::RegisterWorker(
    const dcp::v1::RegisterWorkerRequest& request,
    dcp::v1::RegisterWorkerResponse* response,
    uint32_t heartbeatIntervalSec) {
    (void)heartbeatIntervalSec;
    std::unique_lock<std::shared_mutex> lock(m_rwMutex);

    const std::string& endpoint = request.endpoint();
    auto iter = m_workerMap.find(endpoint);
    if (iter != m_workerMap.end()) {
        iter->second.online = true;
        iter->second.lastHeartbeatMs = m_nowMsProvider();
        response->set_code(0);
        response->set_message("ok");
        response->set_detected_endpoint(endpoint);
        LOG(INFO) << "Worker re-registered: endpoint=" << endpoint;
        return;
    }

    WorkerRecord worker;
    worker.endpoint = endpoint;
    worker.online = true;
    worker.runningTaskCount = 0;
    worker.idleSlotCount = 0;
    worker.lastHeartbeatMs = m_nowMsProvider();
    m_workerMap[endpoint] = worker;

    response->set_code(0);
    response->set_message("ok");
    response->set_detected_endpoint(endpoint);
    LOG(INFO) << "Worker registered: endpoint=" << endpoint;
}

void WorkerStore::Heartbeat(
    const dcp::v1::HeartbeatRequest& request,
    dcp::v1::HeartbeatResponse* response,
    uint64_t heartbeatTimeoutMs) {
    (void)heartbeatTimeoutMs;
    std::unique_lock<std::shared_mutex> lock(m_rwMutex);

    auto iter = m_workerMap.find(request.endpoint());
    if (iter == m_workerMap.end()) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("worker not found");
        return;
    }

    iter->second.lastHeartbeatMs = m_nowMsProvider();
    iter->second.online = true;
    response->set_code(0);
    response->set_message("ok");
}

bool WorkerStore::QueryWorker(
    const std::string& endpoint,
    uint64_t heartbeatTimeoutMs,
    WorkerSnapshot* out) {

    std::shared_lock<std::shared_mutex> lock(m_rwMutex);

    auto iter = m_workerMap.find(endpoint);
    if (iter == m_workerMap.end()) return false;

    const WorkerRecord& w = iter->second;
    uint64_t nowMs = m_nowMsProvider();
    out->endpoint = w.endpoint;
    out->online = w.online && (nowMs - w.lastHeartbeatMs < heartbeatTimeoutMs);
    out->runningTaskCount = w.runningTaskCount;
    out->idleSlotCount = w.idleSlotCount;
    out->lastHeartbeatMs = w.lastHeartbeatMs;
    return true;
}

std::vector<WorkerSnapshot> WorkerStore::GetWorkerSnapshots(uint64_t heartbeatTimeoutMs) {
    std::shared_lock<std::shared_mutex> lock(m_rwMutex);
    std::vector<WorkerSnapshot> snapshots;
    uint64_t nowMs = m_nowMsProvider();
    for (const auto& [ep, w] : m_workerMap) {
        bool isOnline = w.online && (nowMs - w.lastHeartbeatMs < heartbeatTimeoutMs);
        if (isOnline) {
            snapshots.push_back(ToWorkerSnapshotLocked(w));
        }
    }
    return snapshots;
}

void WorkerStore::UnregisterWorker(
    const dcp::v1::UnregisterWorkerRequest& request,
    dcp::v1::UnregisterWorkerResponse* response) {
    std::unique_lock<std::shared_mutex> lock(m_rwMutex);

    auto iter = m_workerMap.find(request.endpoint());
    if (iter == m_workerMap.end()) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("worker not found");
        return;
    }
    m_workerMap.erase(iter);
    response->set_code(0);
    response->set_message("ok");
    LOG(INFO) << "Worker unregistered: endpoint=" << request.endpoint();
}

std::vector<std::string> WorkerStore::GetOfflineWorkerEndpoints(uint64_t heartbeatTimeoutMs) {
    std::shared_lock<std::shared_mutex> lock(m_rwMutex);
    std::vector<std::string> endpoints;
    uint64_t nowMs = m_nowMsProvider();
    for (const auto& [ep, w] : m_workerMap) {
        if (!w.online || (nowMs - w.lastHeartbeatMs >= heartbeatTimeoutMs)) {
            endpoints.push_back(w.endpoint);
        }
    }
    return endpoints;
}

bool WorkerStore::RemoveWorkerByEndpoint(const std::string& endpoint) {
    std::unique_lock<std::shared_mutex> lock(m_rwMutex);
    auto iter = m_workerMap.find(endpoint);
    if (iter != m_workerMap.end()) {
        m_workerMap.erase(iter);
        LOG(INFO) << "Worker removed by endpoint: " << endpoint;
        return true;
    }
    return false;
}

bool WorkerStore::IsWorkerOnline(const std::string& endpoint, uint64_t heartbeatTimeoutMs) {
    std::shared_lock<std::shared_mutex> lock(m_rwMutex);
    auto iter = m_workerMap.find(endpoint);
    if (iter == m_workerMap.end()) return false;
    uint64_t nowMs = m_nowMsProvider();
    return iter->second.online && (nowMs - iter->second.lastHeartbeatMs < heartbeatTimeoutMs);
}

void WorkerStore::RefreshWorkerOnlineLocked(uint64_t heartbeatTimeoutMs) {
    uint64_t nowMs = m_nowMsProvider();
    for (auto& [ep, w] : m_workerMap) {
        if (nowMs - w.lastHeartbeatMs >= heartbeatTimeoutMs) {
            if (w.online) {
                w.online = false;
                LOG(WARNING) << "Worker offline due to heartbeat timeout: " << w.endpoint;
            }
        }
    }
}

WorkerSnapshot WorkerStore::ToWorkerSnapshotLocked(const WorkerRecord& worker) const {
    WorkerSnapshot snapshot;
    snapshot.endpoint = worker.endpoint;
    snapshot.online = worker.online;
    snapshot.runningTaskCount = worker.runningTaskCount;
    snapshot.idleSlotCount = worker.idleSlotCount;
    snapshot.lastHeartbeatMs = worker.lastHeartbeatMs;
    return snapshot;
}

}  // namespace dcp

/**
 * @file WorkerRuntime.cpp
 * @brief Worker 运行时核心实现文件
 */

#include "runtime/WorkerRuntime.h"

#include "butil/logging.h"

namespace dcp {

WorkerRuntime::WorkerRuntime(const std::string& endpoint,
                             const std::string& version,
                             WorkerSchedulerApi* schedulerApi,
                             const BellhopAdapter& bellhopAdapter,
                             uint32_t maxConcurrency)
    : m_endpoint(endpoint),
      m_schedulerApi(schedulerApi),
      m_maxConcurrency(maxConcurrency),
      m_stopped(false) {
    (void)version;
    (void)bellhopAdapter;
    LOG(INFO) << "WorkerRuntime created: endpoint=" << endpoint
              << ", maxConcurrency=" << m_maxConcurrency;
}

WorkerRuntime::~WorkerRuntime() {
    Stop();
}

void WorkerRuntime::Stop() {
    m_stopped.store(true, std::memory_order_release);
    LOG(INFO) << "WorkerRuntime stopped";
}

SimpleError WorkerRuntime::Register() {
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint(m_endpoint);

    dcp::v1::RegisterWorkerResponse response;
    m_schedulerApi->RegisterWorker(request, &response);

    SimpleError error;
    error.code = response.code();
    error.message = response.message();
    return error;
}

SimpleError WorkerRuntime::SendHeartbeat(uint32_t runningTaskCount, uint32_t idleSlotCount) {
    dcp::v1::HeartbeatRequest request;
    request.set_endpoint(m_endpoint);
    request.set_running_task_count(runningTaskCount);
    request.set_idle_slot_count(idleSlotCount);

    dcp::v1::HeartbeatResponse response;
    m_schedulerApi->Heartbeat(request, &response);

    SimpleError error;
    error.code = response.code();
    error.message = response.message();
    return error;
}

SimpleError WorkerRuntime::Unregister() {
    dcp::v1::UnregisterWorkerRequest request;
    request.set_endpoint(m_endpoint);

    dcp::v1::UnregisterWorkerResponse response;
    m_schedulerApi->UnregisterWorker(request, &response);

    SimpleError error;
    error.code = response.code();
    error.message = response.message();
    return error;
}

uint32_t WorkerRuntime::GetRunningTaskCount() const {
    return m_runningTaskCount.load(std::memory_order_relaxed);
}

uint32_t WorkerRuntime::GetIdleSlotCount() const {
    uint32_t running = m_runningTaskCount.load(std::memory_order_relaxed);
    return (running < m_maxConcurrency) ? (m_maxConcurrency - running) : 0;
}

void WorkerRuntime::IncrementRunningCount() {
    m_runningTaskCount.fetch_add(1, std::memory_order_relaxed);
}

void WorkerRuntime::DecrementRunningCount() {
    m_runningTaskCount.fetch_sub(1, std::memory_order_relaxed);
}

}  // namespace dcp

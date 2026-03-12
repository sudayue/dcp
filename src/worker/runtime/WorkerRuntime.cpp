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
                             const BellhopAdapter& bellhopAdapter)
    : m_endpoint(endpoint),
      m_schedulerApi(schedulerApi),
      m_stopped(false) {
    (void)version;
    (void)bellhopAdapter;
    LOG(INFO) << "WorkerRuntime created: endpoint=" << endpoint;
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

SimpleError WorkerRuntime::SendHeartbeat() {
    dcp::v1::HeartbeatRequest request;
    request.set_endpoint(m_endpoint);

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

}  // namespace dcp

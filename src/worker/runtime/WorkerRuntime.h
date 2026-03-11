/**
 * @file WorkerRuntime.h
 * @brief Worker 运行时核心头文件
 */

#ifndef DCP_WORKER_RUNTIME_WORKER_RUNTIME_H
#define DCP_WORKER_RUNTIME_WORKER_RUNTIME_H

#include <atomic>
#include <cstdint>
#include <string>

#include "adapter/BellhopAdapter.h"
#include "model/JobModel.h"
#include "service/SchedulerServiceModel.h"

namespace dcp {

class WorkerRuntime {
public:
    WorkerRuntime(const std::string& endpoint,
                  const std::string& version,
                  WorkerSchedulerApi* schedulerApi,
                  const BellhopAdapter& bellhopAdapter,
                  uint32_t maxConcurrency = 4);

    ~WorkerRuntime();

    SimpleError Register();
    SimpleError SendHeartbeat(uint32_t runningTaskCount, uint32_t idleSlotCount);
    SimpleError Unregister();

    uint32_t GetRunningTaskCount() const;
    uint32_t GetIdleSlotCount() const;
    uint32_t GetMaxConcurrency() const { return m_maxConcurrency; }

    void IncrementRunningCount();
    void DecrementRunningCount();

    void Stop();

private:
    std::string m_endpoint;
    WorkerSchedulerApi* m_schedulerApi;
    uint32_t m_maxConcurrency;
    std::atomic<bool> m_stopped;
    std::atomic<uint32_t> m_runningTaskCount{0};
};

}  // namespace dcp

#endif  // DCP_WORKER_RUNTIME_WORKER_RUNTIME_H

/** @brief Worker 注册的锁外探测与票号提交协调 */
#ifndef DCP_PLATFORM_RUNTIME_NODE__WORKER_REGISTRATION_H
#define DCP_PLATFORM_RUNTIME_NODE__WORKER_REGISTRATION_H
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "core/node/WorkerTypes.h"

namespace dcp {
class WorkerService;
using WorkerProbeFunction = std::function<WorkerProbeResult(const std::string&)>;
struct WorkerRegistrationRequest
{
    std::string endpoint;
    std::string instanceId;
    std::uint32_t capacity = 0;
};
struct WorkerRegistrationResult
{
    bool accepted = false;
    std::string message;
};
class WorkerRegistration
{
public:
    WorkerRegistration(WorkerService& service, WorkerProbeFunction probe);
    ~WorkerRegistration();
    WorkerRegistrationResult Register(const WorkerRegistrationRequest& request);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp
#endif

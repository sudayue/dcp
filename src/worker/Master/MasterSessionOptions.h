/** @brief Worker 控制面会话配置值 */
#ifndef DCP_WORKER_MASTER_MASTER_SESSION_OPTIONS_H
#define DCP_WORKER_MASTER_MASTER_SESSION_OPTIONS_H
#include <chrono>
#include <string>

namespace dcp {
struct MasterSessionOptions
{
    std::string masterAddress;
    std::string workerEndpoint;
    std::string workerInstanceId;
    int maxConcurrency = 4;
    std::chrono::milliseconds heartbeatInterval{5000};
    int rpcTimeoutMs = 3000;
};
}  // namespace dcp
#endif

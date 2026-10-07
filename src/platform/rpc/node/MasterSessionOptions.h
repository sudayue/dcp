/** @brief Worker 控制面会话配置值 */
#ifndef DCP_PLATFORM_RPC_NODE__MASTER_SESSION_OPTIONS_H
#define DCP_PLATFORM_RPC_NODE__MASTER_SESSION_OPTIONS_H
#include <chrono>
#include <string>

namespace dcp {
/** @brief 控制面通信策略，不含由应用装配的身份与容量。 */
struct MasterSessionPolicy
{
    std::chrono::milliseconds heartbeatInterval{5000};
    int rpcTimeoutMs = 3000;
};

/** @brief 校验控制面通信数值；无效时抛出 std::invalid_argument。 */
void ValidateMasterSessionPolicy(const MasterSessionPolicy& policy);

struct MasterSessionOptions
{
    std::string masterAddress;
    std::string workerEndpoint;
    std::string workerInstanceId;
    int maxConcurrency = 4;
    MasterSessionPolicy policy;
};
}  // namespace dcp
#endif

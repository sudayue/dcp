/**
 * @file WorkerProbeClient.h
 * @brief Master 反向探测 Worker v3 执行服务客户端
 */

#ifndef DCP_PLATFORM_RPC_NODE__WORKER_PROBE_CLIENT_H
#define DCP_PLATFORM_RPC_NODE__WORKER_PROBE_CLIENT_H

#include <cstdint>
#include <string>

#include "core/node/WorkerTypes.h"

namespace dcp {

/** @brief Worker Probe 客户端超时配置 */
struct WorkerProbeClientOptions
{
    int connectTimeoutMs = 1000;
    int timeoutMs = 1000;
};

/** @brief 对固定 Worker endpoint 发起一次无自动重试的 v3 Probe。 */
class WorkerProbeClient final
{
public:
    explicit WorkerProbeClient(WorkerProbeClientOptions options = {});

    /** @brief 探测 endpoint 当前实际 Worker instance 与 capacity */
    /** @brief 校验 v3 版本、实际 UUID 与容量；每次探测禁用自动重试。 */
    WorkerProbeResult Probe(const std::string& endpoint) const;

private:
    WorkerProbeClientOptions m_options;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_RPC_NODE__WORKER_PROBE_CLIENT_H

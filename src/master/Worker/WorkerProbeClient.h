/**
 * @file WorkerProbeClient.h
 * @brief Master 反向探测 Worker v2 执行服务客户端
 */

#ifndef DCP_MASTER_WORKER_WORKER_PROBE_CLIENT_H
#define DCP_MASTER_WORKER_WORKER_PROBE_CLIENT_H

#include <cstdint>
#include <string>

namespace dcp {

/** @brief Worker Probe 客户端超时配置 */
struct WorkerProbeClientOptions
{
    int connectTimeoutMs = 1000;
    int timeoutMs = 1000;
};

/** @brief Worker Probe 归一化结果 */
struct WorkerProbeResult
{
    bool succeeded = false;
    std::string instanceId;
    std::uint32_t capacity = 0;
    std::string message;
};

/** @brief 对固定 Worker endpoint 发起一次无自动重试的 v2 Probe */
class WorkerProbeClient final
{
public:
    explicit WorkerProbeClient(WorkerProbeClientOptions options = {});

    /** @brief 探测 endpoint 当前实际 Worker instance 与 capacity */
    WorkerProbeResult Probe(const std::string& endpoint) const;

private:
    WorkerProbeClientOptions m_options;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_PROBE_CLIENT_H

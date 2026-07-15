/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

/**
 * @file PluginMetrics.h
 * @brief 插件框架 bvar 指标聚合
 */

#ifndef DCP_COMMON_OBSERVABILITY_PLUGIN_METRICS_H
#define DCP_COMMON_OBSERVABILITY_PLUGIN_METRICS_H

#include <cstdint>

#include <bvar/latency_recorder.h>
#include <bvar/reducer.h>
#include <bvar/status.h>

namespace dcp {

struct PluginMetricsSnapshot
{
    std::int64_t registrationSuccess = 0;
    std::int64_t registrationRejected = 0;
    std::int64_t authenticationRejected = 0;
    std::int64_t endpointRejected = 0;
    std::int64_t handshakeRejected = 0;
    std::int64_t renewSuccess = 0;
    std::int64_t renewRejected = 0;
    std::int64_t eviction = 0;
    std::int64_t snapshotAccepted = 0;
    std::int64_t snapshotRejected = 0;
    std::int64_t queueRejected = 0;
    std::int64_t executionError = 0;
    std::int64_t routeUnavailable = 0;
    std::int64_t routeMismatch = 0;
    std::int64_t dispatchRetry = 0;
    std::int64_t transportError = 0;
    std::int64_t executionTimeout = 0;
    std::int64_t staleOperation = 0;
    std::int64_t catalogConflict = 0;
    std::int64_t metadataDegraded = 0;
};

/**
 * @class PluginMetrics
 * @brief 统一暴露插件注册、路由、执行和持久化指标
 */
class PluginMetrics
{
public:
    static PluginMetrics& Instance();

    void RecordRegistrationSuccess(std::int64_t latencyUs);
    void RecordRegistrationRejected();
    void RecordAuthenticationRejected();
    void RecordEndpointRejected();
    void RecordHandshakeSuccess(std::int64_t latencyUs);
    void RecordHandshakeRejected(std::int64_t latencyUs);
    void RecordRenewSuccess();
    void RecordRenewRejected();
    void RecordEviction();
    void RecordSnapshotAccepted();
    void RecordSnapshotRejected();
    void RecordQueueRejected();
    void RecordExecutionError();
    void RecordExecutionLatency(std::int64_t latencyUs);
    void RecordRouteUnavailable();
    void RecordRouteMismatch();
    void RecordDispatchRetry();
    void RecordTransportError();
    void RecordExecutionTimeout();
    void RecordStaleOperation();
    void RecordCatalogConflict();
    void RecordMetadataDegraded();
    void SetLivePluginInstances(std::int64_t count);
    void SetLiveWorkerInstances(std::int64_t count);
    void SetInflightExecutions(std::int64_t count);

    PluginMetricsSnapshot Snapshot() const;

private:
    PluginMetrics();

    bvar::Adder<std::int64_t> m_registrationSuccess;
    bvar::Adder<std::int64_t> m_registrationRejected;
    bvar::Adder<std::int64_t> m_authenticationRejected;
    bvar::Adder<std::int64_t> m_endpointRejected;
    bvar::Adder<std::int64_t> m_handshakeRejected;
    bvar::Adder<std::int64_t> m_renewSuccess;
    bvar::Adder<std::int64_t> m_renewRejected;
    bvar::Adder<std::int64_t> m_eviction;
    bvar::Adder<std::int64_t> m_snapshotAccepted;
    bvar::Adder<std::int64_t> m_snapshotRejected;
    bvar::Adder<std::int64_t> m_queueRejected;
    bvar::Adder<std::int64_t> m_executionError;
    bvar::Adder<std::int64_t> m_routeUnavailable;
    bvar::Adder<std::int64_t> m_routeMismatch;
    bvar::Adder<std::int64_t> m_dispatchRetry;
    bvar::Adder<std::int64_t> m_transportError;
    bvar::Adder<std::int64_t> m_executionTimeout;
    bvar::Adder<std::int64_t> m_staleOperation;
    bvar::Adder<std::int64_t> m_catalogConflict;
    bvar::Adder<std::int64_t> m_metadataDegraded;
    bvar::Status<std::int64_t> m_livePluginInstances;
    bvar::Status<std::int64_t> m_liveWorkerInstances;
    bvar::Status<std::int64_t> m_inflightExecutions;
    bvar::LatencyRecorder m_registrationLatency;
    bvar::LatencyRecorder m_handshakeLatency;
    bvar::LatencyRecorder m_executionLatency;
};

}  // namespace dcp

#endif  // DCP_COMMON_OBSERVABILITY_PLUGIN_METRICS_H

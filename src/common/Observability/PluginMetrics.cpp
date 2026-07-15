/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

/**
 * @file PluginMetrics.cpp
 * @brief 插件框架 bvar 指标聚合实现
 */

#include "PluginMetrics.h"

namespace dcp {

PluginMetrics& PluginMetrics::Instance()
{
    static PluginMetrics metrics;
    return metrics;
}

PluginMetrics::PluginMetrics()
    : m_registrationSuccess("dcp_plugin_registration_success_total"),
      m_registrationRejected("dcp_plugin_registration_rejected_total"),
      m_authenticationRejected("dcp_plugin_authentication_rejected_total"),
      m_endpointRejected("dcp_plugin_endpoint_rejected_total"),
      m_handshakeRejected("dcp_plugin_handshake_rejected_total"),
      m_renewSuccess("dcp_plugin_renew_success_total"),
      m_renewRejected("dcp_plugin_renew_rejected_total"),
      m_eviction("dcp_plugin_eviction_total"),
      m_snapshotAccepted("dcp_plugin_snapshot_accepted_total"),
      m_snapshotRejected("dcp_plugin_snapshot_rejected_total"),
      m_queueRejected("dcp_plugin_execution_queue_rejected_total"),
      m_executionError("dcp_plugin_execution_error_total"),
      m_routeUnavailable("dcp_plugin_route_unavailable_total"),
      m_routeMismatch("dcp_plugin_route_mismatch_total"),
      m_dispatchRetry("dcp_plugin_dispatch_retry_total"),
      m_transportError("dcp_plugin_transport_error_total"),
      m_executionTimeout("dcp_plugin_execution_timeout_total"),
      m_staleOperation("dcp_plugin_stale_operation_total"),
      m_catalogConflict("dcp_plugin_catalog_conflict_total"),
      m_metadataDegraded("dcp_plugin_metadata_degraded_total"),
      m_livePluginInstances("dcp_plugin_live_instances", 0),
      m_liveWorkerInstances("dcp_plugin_live_worker_instances", 0),
      m_inflightExecutions("dcp_plugin_inflight_executions", 0),
      m_registrationLatency("dcp_plugin_registration"),
      m_handshakeLatency("dcp_plugin_handshake"),
      m_executionLatency("dcp_plugin_execution")
{
}

void PluginMetrics::RecordRegistrationSuccess(std::int64_t latencyUs)
{
    m_registrationSuccess << 1;
    m_registrationLatency << latencyUs;
}

void PluginMetrics::RecordRegistrationRejected()
{
    m_registrationRejected << 1;
}

void PluginMetrics::RecordAuthenticationRejected()
{
    m_authenticationRejected << 1;
}

void PluginMetrics::RecordEndpointRejected()
{
    m_endpointRejected << 1;
}

void PluginMetrics::RecordHandshakeSuccess(std::int64_t latencyUs)
{
    m_handshakeLatency << latencyUs;
}

void PluginMetrics::RecordHandshakeRejected(std::int64_t latencyUs)
{
    m_handshakeRejected << 1;
    m_handshakeLatency << latencyUs;
}

void PluginMetrics::RecordRenewSuccess()
{
    m_renewSuccess << 1;
}

void PluginMetrics::RecordRenewRejected()
{
    m_renewRejected << 1;
}

void PluginMetrics::RecordEviction()
{
    m_eviction << 1;
}

void PluginMetrics::RecordSnapshotAccepted()
{
    m_snapshotAccepted << 1;
}

void PluginMetrics::RecordSnapshotRejected()
{
    m_snapshotRejected << 1;
}

void PluginMetrics::RecordQueueRejected()
{
    m_queueRejected << 1;
}

void PluginMetrics::RecordExecutionError()
{
    m_executionError << 1;
}

void PluginMetrics::RecordExecutionLatency(std::int64_t latencyUs)
{
    m_executionLatency << latencyUs;
}

void PluginMetrics::RecordRouteUnavailable()
{
    m_routeUnavailable << 1;
}

void PluginMetrics::RecordRouteMismatch()
{
    m_routeMismatch << 1;
}

void PluginMetrics::RecordDispatchRetry()
{
    m_dispatchRetry << 1;
}

void PluginMetrics::RecordTransportError()
{
    m_transportError << 1;
}

void PluginMetrics::RecordExecutionTimeout()
{
    m_executionTimeout << 1;
}

void PluginMetrics::RecordStaleOperation()
{
    m_staleOperation << 1;
}

void PluginMetrics::RecordCatalogConflict()
{
    m_catalogConflict << 1;
}

void PluginMetrics::RecordMetadataDegraded()
{
    m_metadataDegraded << 1;
}

void PluginMetrics::SetLivePluginInstances(std::int64_t count)
{
    m_livePluginInstances.set_value(count);
}

void PluginMetrics::SetLiveWorkerInstances(std::int64_t count)
{
    m_liveWorkerInstances.set_value(count);
}

void PluginMetrics::SetInflightExecutions(std::int64_t count)
{
    m_inflightExecutions.set_value(count);
}

PluginMetricsSnapshot PluginMetrics::Snapshot() const
{
    PluginMetricsSnapshot snapshot;
    snapshot.registrationSuccess = m_registrationSuccess.get_value();
    snapshot.registrationRejected = m_registrationRejected.get_value();
    snapshot.authenticationRejected = m_authenticationRejected.get_value();
    snapshot.endpointRejected = m_endpointRejected.get_value();
    snapshot.handshakeRejected = m_handshakeRejected.get_value();
    snapshot.renewSuccess = m_renewSuccess.get_value();
    snapshot.renewRejected = m_renewRejected.get_value();
    snapshot.eviction = m_eviction.get_value();
    snapshot.snapshotAccepted = m_snapshotAccepted.get_value();
    snapshot.snapshotRejected = m_snapshotRejected.get_value();
    snapshot.queueRejected = m_queueRejected.get_value();
    snapshot.executionError = m_executionError.get_value();
    snapshot.routeUnavailable = m_routeUnavailable.get_value();
    snapshot.routeMismatch = m_routeMismatch.get_value();
    snapshot.dispatchRetry = m_dispatchRetry.get_value();
    snapshot.transportError = m_transportError.get_value();
    snapshot.executionTimeout = m_executionTimeout.get_value();
    snapshot.staleOperation = m_staleOperation.get_value();
    snapshot.catalogConflict = m_catalogConflict.get_value();
    snapshot.metadataDegraded = m_metadataDegraded.get_value();
    return snapshot;
}

}  // namespace dcp

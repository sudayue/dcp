/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

#include <gtest/gtest.h>

#include "Observability/PluginMetrics.h"

namespace dcp {
namespace {

TEST(PluginMetricsTest, RecordsEveryFailureDomain)
{
    auto& metrics = PluginMetrics::Instance();
    const PluginMetricsSnapshot before = metrics.Snapshot();

    metrics.RecordRegistrationSuccess(10);
    metrics.RecordRegistrationRejected();
    metrics.RecordAuthenticationRejected();
    metrics.RecordEndpointRejected();
    metrics.RecordHandshakeSuccess(15);
    metrics.RecordHandshakeRejected(20);
    metrics.RecordRenewSuccess();
    metrics.RecordRenewRejected();
    metrics.RecordEviction();
    metrics.RecordSnapshotAccepted();
    metrics.RecordSnapshotRejected();
    metrics.RecordQueueRejected();
    metrics.RecordExecutionError();
    metrics.RecordExecutionLatency(30);
    metrics.RecordRouteUnavailable();
    metrics.RecordRouteMismatch();
    metrics.RecordDispatchRetry();
    metrics.RecordTransportError();
    metrics.RecordExecutionTimeout();
    metrics.RecordStaleOperation();
    metrics.RecordCatalogConflict();
    metrics.RecordMetadataDegraded();

    const PluginMetricsSnapshot after = metrics.Snapshot();
    EXPECT_EQ(after.registrationSuccess, before.registrationSuccess + 1);
    EXPECT_EQ(after.registrationRejected, before.registrationRejected + 1);
    EXPECT_EQ(after.authenticationRejected, before.authenticationRejected + 1);
    EXPECT_EQ(after.endpointRejected, before.endpointRejected + 1);
    EXPECT_EQ(after.handshakeRejected, before.handshakeRejected + 1);
    EXPECT_EQ(after.renewSuccess, before.renewSuccess + 1);
    EXPECT_EQ(after.renewRejected, before.renewRejected + 1);
    EXPECT_EQ(after.eviction, before.eviction + 1);
    EXPECT_EQ(after.snapshotAccepted, before.snapshotAccepted + 1);
    EXPECT_EQ(after.snapshotRejected, before.snapshotRejected + 1);
    EXPECT_EQ(after.queueRejected, before.queueRejected + 1);
    EXPECT_EQ(after.executionError, before.executionError + 1);
    EXPECT_EQ(after.routeUnavailable, before.routeUnavailable + 1);
    EXPECT_EQ(after.routeMismatch, before.routeMismatch + 1);
    EXPECT_EQ(after.dispatchRetry, before.dispatchRetry + 1);
    EXPECT_EQ(after.transportError, before.transportError + 1);
    EXPECT_EQ(after.executionTimeout, before.executionTimeout + 1);
    EXPECT_EQ(after.staleOperation, before.staleOperation + 1);
    EXPECT_EQ(after.catalogConflict, before.catalogConflict + 1);
    EXPECT_EQ(after.metadataDegraded, before.metadataDegraded + 1);
}

}  // namespace
}  // namespace dcp

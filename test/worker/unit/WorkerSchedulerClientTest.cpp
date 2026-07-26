/**
 * @file WorkerSchedulerClientTest.cpp
 * @brief WorkerSchedulerClient unit tests
 *
 * Tests core WorkerSchedulerClient functionality:
 * - Construction/destruction
 * - Init parameter validation (empty address rejection, valid address no-crash)
 * - API call safety (calls without Init should not crash)
 * - Multiple client independence
 */

#include <gtest/gtest.h>

#include <string>

#include "Runtime/WorkerRegistrationRecovery.h"
#include "Runtime/WorkerSchedulerClient.h"

namespace dcp {

TEST(WorkerSchedulerClientTest, Constructor_NoThrow)
{
    EXPECT_NO_THROW(WorkerSchedulerClient client);
}

TEST(WorkerSchedulerClientTest, Init_ValidAddress)
{
    WorkerSchedulerClient client;
    EXPECT_NO_THROW({ client.Init("127.0.0.1:8710"); });
}

TEST(WorkerSchedulerClientTest, Init_EmptyAddress)
{
    WorkerSchedulerClient client;
    EXPECT_FALSE(client.Init(""));
}

TEST(WorkerSchedulerClientTest, Init_InvalidAddressFormat)
{
    WorkerSchedulerClient client;
    EXPECT_NO_THROW({ client.Init("invalid-address"); });
}

TEST(WorkerSchedulerClientTest, RegisterWorker_WithoutInit)
{
    WorkerSchedulerClient client;
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9000");
    request.set_worker_instance_id("test-worker-instance");
    dcp::v1::RegisterWorkerResponse response;
    SchedulerRpcResult result;
    EXPECT_NO_THROW({ result = client.RegisterWorker(request, &response); });
    EXPECT_FALSE(result.transportSucceeded);
    EXPECT_EQ(kLegacySchedulerUnavailableCode, result.businessCode);
    EXPECT_EQ(response.message(), result.message);
}

TEST(WorkerSchedulerClientTest, UnregisterWorker_WithoutInit)
{
    WorkerSchedulerClient client;
    dcp::v1::UnregisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9000");
    dcp::v1::UnregisterWorkerResponse response;
    EXPECT_NO_THROW({ client.UnregisterWorker(request, &response); });
}

TEST(WorkerSchedulerClientTest, MultipleClients_Independent)
{
    WorkerSchedulerClient client1;
    WorkerSchedulerClient client2;
    EXPECT_NO_THROW({
        client1.Init("127.0.0.1:8711");
        client2.Init("127.0.0.1:8712");
    });
}

TEST(WorkerSchedulerClientTest, Init_MultipleTimes)
{
    WorkerSchedulerClient client;
    EXPECT_NO_THROW({
        client.Init("127.0.0.1:8710");
        client.Init("127.0.0.1:8711");
        client.Init("127.0.0.1:8712");
    });
}

TEST(WorkerRegistrationRecoveryTest, NotFoundUsesConditionalRegistration)
{
    dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
    snapshotResponse.mutable_status()->set_code(dcp::v1::OPERATION_CODE_NOT_FOUND);
    snapshotResponse.set_master_epoch("master-new");
    dcp::v1::RegisterWorkerRequest capturedRequest;
    const WorkerRegistrationRecoveryResult result = RecoverWorkerRegistration(
        snapshotResponse, "worker-a", "instance-a",
        [&capturedRequest](const dcp::v1::RegisterWorkerRequest& request, dcp::v1::RegisterWorkerResponse* response) {
            capturedRequest = request;
            response->set_code(0);
            response->set_master_epoch("master-new");
            response->set_disposition(dcp::v1::REGISTER_WORKER_DISPOSITION_ACCEPTED);
        });

    EXPECT_EQ(WorkerRegistrationRecoveryStatus::kRecovered, result.status);
    EXPECT_EQ("master-new", result.masterEpoch);
    EXPECT_EQ("worker-a", capturedRequest.endpoint());
    EXPECT_EQ("instance-a", capturedRequest.worker_instance_id());
    EXPECT_TRUE(capturedRequest.only_if_absent());
}

TEST(WorkerRegistrationRecoveryTest, ConcurrentReplacementIsNeverOverwritten)
{
    dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
    snapshotResponse.mutable_status()->set_code(dcp::v1::OPERATION_CODE_NOT_FOUND);
    int registerCount = 0;
    const WorkerRegistrationRecoveryResult result = RecoverWorkerRegistration(
        snapshotResponse, "worker-a", "instance-a",
        [&registerCount](const dcp::v1::RegisterWorkerRequest& request, dcp::v1::RegisterWorkerResponse* response) {
            ++registerCount;
            EXPECT_TRUE(request.only_if_absent());
            response->set_code(1003);
            response->set_disposition(dcp::v1::REGISTER_WORKER_DISPOSITION_ENDPOINT_OCCUPIED);
        });

    EXPECT_EQ(1, registerCount);
    EXPECT_EQ(WorkerRegistrationRecoveryStatus::kEndpointOccupied, result.status);
}

TEST(WorkerRegistrationRecoveryTest, NonNotFoundResponseDoesNotRegister)
{
    dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
    snapshotResponse.mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
    int registerCount = 0;
    const WorkerRegistrationRecoveryResult result = RecoverWorkerRegistration(
        snapshotResponse, "worker-a", "instance-a",
        [&registerCount](const dcp::v1::RegisterWorkerRequest&, dcp::v1::RegisterWorkerResponse*) { ++registerCount; });

    EXPECT_EQ(0, registerCount);
    EXPECT_EQ(WorkerRegistrationRecoveryStatus::kNotRequired, result.status);
}

TEST(WorkerRegistrationRecoveryTest, ClassifiesSnapshotSessionConflictWithoutRegistering)
{
    dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
    snapshotResponse.mutable_status()->set_code(dcp::v1::OPERATION_CODE_ALREADY_EXISTS);
    int registerCount = 0;

    const auto result = RecoverWorkerRegistration(
        snapshotResponse, "worker-a", "instance-a",
        [&registerCount](const dcp::v1::RegisterWorkerRequest&, dcp::v1::RegisterWorkerResponse*) { ++registerCount; });

    EXPECT_EQ(WorkerRegistrationRecoveryStatus::kSessionConflict, result.status);
    EXPECT_EQ(0, registerCount);
}

TEST(WorkerRegistrationRecoveryTest, ClassifiesInvalidSnapshotWithoutRegistering)
{
    dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
    snapshotResponse.mutable_status()->set_code(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT);
    int registerCount = 0;

    const auto result = RecoverWorkerRegistration(
        snapshotResponse, "worker-a", "instance-a",
        [&registerCount](const dcp::v1::RegisterWorkerRequest&, dcp::v1::RegisterWorkerResponse*) { ++registerCount; });

    EXPECT_EQ(WorkerRegistrationRecoveryStatus::kInvalidSnapshot, result.status);
    EXPECT_EQ(0, registerCount);
}

TEST(WorkerRegistrationRecoveryTest, MasterRestartReregistersAndImmediatelyReplaysSameSnapshot)
{
    dcp::v1::ReportWorkerSnapshotRequest snapshotRequest;
    snapshotRequest.set_endpoint("worker-a");
    snapshotRequest.set_worker_instance_id("instance-a");
    snapshotRequest.set_revision(42);
    snapshotRequest.add_supported_route_keys("model/7");
    snapshotRequest.set_active_tasks(1);
    snapshotRequest.set_max_tasks(4);
    dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
    snapshotResponse.mutable_status()->set_code(dcp::v1::OPERATION_CODE_NOT_FOUND);
    snapshotResponse.set_master_epoch("master-new");
    dcp::v1::ReportWorkerSnapshotRequest replayedRequest;
    dcp::v1::ReportWorkerSnapshotResponse replayResponse;
    int registerCount = 0;
    int replayCount = 0;

    const auto result = RecoverWorkerRegistrationAndReplay(
        snapshotRequest, snapshotResponse, "worker-a", "instance-a",
        [&registerCount](const dcp::v1::RegisterWorkerRequest& request, dcp::v1::RegisterWorkerResponse* response) {
            ++registerCount;
            EXPECT_TRUE(request.only_if_absent());
            response->set_code(0);
            response->set_master_epoch("master-new");
            response->set_disposition(dcp::v1::REGISTER_WORKER_DISPOSITION_ACCEPTED);
        },
        [&replayCount, &replayedRequest](const dcp::v1::ReportWorkerSnapshotRequest& request,
                                         dcp::v1::ReportWorkerSnapshotResponse* response) {
            ++replayCount;
            replayedRequest = request;
            response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        },
        []() { return false; }, &replayResponse);

    EXPECT_EQ(WorkerRegistrationRecoveryStatus::kRecovered, result.status);
    EXPECT_TRUE(result.snapshotReplayed);
    EXPECT_EQ(1, registerCount);
    EXPECT_EQ(1, replayCount);
    EXPECT_EQ(snapshotRequest.SerializeAsString(), replayedRequest.SerializeAsString());
    EXPECT_EQ(42U, replayedRequest.revision());
}

TEST(WorkerRegistrationRecoveryTest, StopRequestPreventsRegistrationAndSnapshotReplay)
{
    dcp::v1::ReportWorkerSnapshotRequest snapshotRequest;
    snapshotRequest.set_endpoint("worker-a");
    snapshotRequest.set_worker_instance_id("instance-a");
    snapshotRequest.set_revision(1);
    dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
    snapshotResponse.mutable_status()->set_code(dcp::v1::OPERATION_CODE_NOT_FOUND);
    dcp::v1::ReportWorkerSnapshotResponse replayResponse;
    int registerCount = 0;
    int replayCount = 0;

    const auto result = RecoverWorkerRegistrationAndReplay(
        snapshotRequest, snapshotResponse, "worker-a", "instance-a",
        [&registerCount](const dcp::v1::RegisterWorkerRequest&, dcp::v1::RegisterWorkerResponse*) { ++registerCount; },
        [&replayCount](const dcp::v1::ReportWorkerSnapshotRequest&, dcp::v1::ReportWorkerSnapshotResponse*) {
            ++replayCount;
        },
        []() { return true; }, &replayResponse);

    EXPECT_EQ(WorkerRegistrationRecoveryStatus::kFailed, result.status);
    EXPECT_FALSE(result.snapshotReplayed);
    EXPECT_EQ(0, registerCount);
    EXPECT_EQ(0, replayCount);
}

}  // namespace dcp

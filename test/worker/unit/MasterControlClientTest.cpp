/**
 * @file MasterControlClientTest.cpp
 * @brief MasterControlClient unit tests
 *
 * Tests core MasterControlClient functionality:
 * - Construction/destruction
 * - Init parameter validation (empty address rejection, valid address no-crash)
 * - API call safety (calls without Init should not crash)
 * - Multiple client independence
 */

#include <gtest/gtest.h>

#include <string>

#include "Control/RegistrationRecovery.h"
#include "Control/MasterControlClient.h"

namespace dcp {

TEST(MasterControlClientTest, Constructor_NoThrow)
{
    EXPECT_NO_THROW(MasterControlClient client);
}

TEST(MasterControlClientTest, Init_ValidAddress)
{
    MasterControlClient client;
    EXPECT_NO_THROW({ client.Init("127.0.0.1:8710"); });
}

TEST(MasterControlClientTest, Init_EmptyAddress)
{
    MasterControlClient client;
    EXPECT_FALSE(client.Init(""));
}

TEST(MasterControlClientTest, Init_InvalidAddressFormat)
{
    MasterControlClient client;
    EXPECT_NO_THROW({ client.Init("invalid-address"); });
}

TEST(MasterControlClientTest, RegisterWorker_WithoutInit)
{
    MasterControlClient client;
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9000");
    request.set_worker_instance_id("test-worker-instance");
    dcp::v1::RegisterWorkerResponse response;
    ControlRpcResult result;
    EXPECT_NO_THROW({ result = client.RegisterWorker(request, &response); });
    EXPECT_FALSE(result.transportSucceeded);
    EXPECT_EQ(kLegacySchedulerUnavailableCode, result.businessCode);
    EXPECT_EQ(response.message(), result.message);
}

TEST(MasterControlClientTest, UnregisterWorker_WithoutInit)
{
    MasterControlClient client;
    dcp::v1::UnregisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9000");
    dcp::v1::UnregisterWorkerResponse response;
    EXPECT_NO_THROW({ client.UnregisterWorker(request, &response); });
}

TEST(MasterControlClientTest, MultipleClients_Independent)
{
    MasterControlClient client1;
    MasterControlClient client2;
    EXPECT_NO_THROW({
        client1.Init("127.0.0.1:8711");
        client2.Init("127.0.0.1:8712");
    });
}

TEST(MasterControlClientTest, Init_MultipleTimes)
{
    MasterControlClient client;
    EXPECT_NO_THROW({
        client.Init("127.0.0.1:8710");
        client.Init("127.0.0.1:8711");
        client.Init("127.0.0.1:8712");
    });
}

TEST(RegistrationRecoveryTest, NotFoundUsesConditionalRegistration)
{
    dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
    snapshotResponse.mutable_status()->set_code(dcp::v1::OPERATION_CODE_NOT_FOUND);
    snapshotResponse.set_master_epoch("master-new");
    dcp::v1::RegisterWorkerRequest capturedRequest;
    const RegistrationRecoveryResult result = RecoverRegistration(
        snapshotResponse, "worker-a", "instance-a",
        [&capturedRequest](const dcp::v1::RegisterWorkerRequest& request, dcp::v1::RegisterWorkerResponse* response) {
            capturedRequest = request;
            response->set_code(0);
            response->set_master_epoch("master-new");
            response->set_disposition(dcp::v1::REGISTER_WORKER_DISPOSITION_ACCEPTED);
        });

    EXPECT_EQ(RegistrationRecoveryStatus::kRecovered, result.status);
    EXPECT_EQ("master-new", result.masterEpoch);
    EXPECT_EQ("worker-a", capturedRequest.endpoint());
    EXPECT_EQ("instance-a", capturedRequest.worker_instance_id());
    EXPECT_TRUE(capturedRequest.only_if_absent());
}

TEST(RegistrationRecoveryTest, ConcurrentReplacementIsNeverOverwritten)
{
    dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
    snapshotResponse.mutable_status()->set_code(dcp::v1::OPERATION_CODE_NOT_FOUND);
    int registerCount = 0;
    const RegistrationRecoveryResult result = RecoverRegistration(
        snapshotResponse, "worker-a", "instance-a",
        [&registerCount](const dcp::v1::RegisterWorkerRequest& request, dcp::v1::RegisterWorkerResponse* response) {
            ++registerCount;
            EXPECT_TRUE(request.only_if_absent());
            response->set_code(1003);
            response->set_disposition(dcp::v1::REGISTER_WORKER_DISPOSITION_ENDPOINT_OCCUPIED);
        });

    EXPECT_EQ(1, registerCount);
    EXPECT_EQ(RegistrationRecoveryStatus::kEndpointOccupied, result.status);
}

TEST(RegistrationRecoveryTest, NonNotFoundResponseDoesNotRegister)
{
    dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
    snapshotResponse.mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
    int registerCount = 0;
    const RegistrationRecoveryResult result = RecoverRegistration(
        snapshotResponse, "worker-a", "instance-a",
        [&registerCount](const dcp::v1::RegisterWorkerRequest&, dcp::v1::RegisterWorkerResponse*) { ++registerCount; });

    EXPECT_EQ(0, registerCount);
    EXPECT_EQ(RegistrationRecoveryStatus::kNotRequired, result.status);
}

TEST(RegistrationRecoveryTest, ClassifiesSnapshotSessionConflictWithoutRegistering)
{
    dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
    snapshotResponse.mutable_status()->set_code(dcp::v1::OPERATION_CODE_ALREADY_EXISTS);
    int registerCount = 0;

    const auto result = RecoverRegistration(
        snapshotResponse, "worker-a", "instance-a",
        [&registerCount](const dcp::v1::RegisterWorkerRequest&, dcp::v1::RegisterWorkerResponse*) { ++registerCount; });

    EXPECT_EQ(RegistrationRecoveryStatus::kSessionConflict, result.status);
    EXPECT_EQ(0, registerCount);
}

TEST(RegistrationRecoveryTest, ClassifiesInvalidSnapshotWithoutRegistering)
{
    dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
    snapshotResponse.mutable_status()->set_code(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT);
    int registerCount = 0;

    const auto result = RecoverRegistration(
        snapshotResponse, "worker-a", "instance-a",
        [&registerCount](const dcp::v1::RegisterWorkerRequest&, dcp::v1::RegisterWorkerResponse*) { ++registerCount; });

    EXPECT_EQ(RegistrationRecoveryStatus::kInvalidSnapshot, result.status);
    EXPECT_EQ(0, registerCount);
}

TEST(RegistrationRecoveryTest, MasterRestartReregistersAndImmediatelyReplaysSameSnapshot)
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

    const auto result = RecoverRegistrationAndReplay(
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

    EXPECT_EQ(RegistrationRecoveryStatus::kRecovered, result.status);
    EXPECT_TRUE(result.snapshotReplayed);
    EXPECT_EQ(1, registerCount);
    EXPECT_EQ(1, replayCount);
    EXPECT_EQ(snapshotRequest.SerializeAsString(), replayedRequest.SerializeAsString());
    EXPECT_EQ(42U, replayedRequest.revision());
}

TEST(RegistrationRecoveryTest, StopRequestPreventsRegistrationAndSnapshotReplay)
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

    const auto result = RecoverRegistrationAndReplay(
        snapshotRequest, snapshotResponse, "worker-a", "instance-a",
        [&registerCount](const dcp::v1::RegisterWorkerRequest&, dcp::v1::RegisterWorkerResponse*) { ++registerCount; },
        [&replayCount](const dcp::v1::ReportWorkerSnapshotRequest&, dcp::v1::ReportWorkerSnapshotResponse*) {
            ++replayCount;
        },
        []() { return true; }, &replayResponse);

    EXPECT_EQ(RegistrationRecoveryStatus::kFailed, result.status);
    EXPECT_FALSE(result.snapshotReplayed);
    EXPECT_EQ(0, registerCount);
    EXPECT_EQ(0, replayCount);
}

}  // namespace dcp

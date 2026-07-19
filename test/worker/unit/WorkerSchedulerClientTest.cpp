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
    EXPECT_NO_THROW({ client.RegisterWorker(request, &response); });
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

}  // namespace dcp

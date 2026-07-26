/**
 * @file WorkerSnapshotReporterTest.cpp
 * @brief Worker 快照上报器单元测试
 */

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Runtime/WorkerSnapshotReporter.h"

namespace dcp {
namespace {

template <typename TPredicate>
bool WaitUntil(TPredicate predicate, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return predicate();
}

WorkerSnapshotReporterOptions FastOptions()
{
    WorkerSnapshotReporterOptions options;
    options.debounce = std::chrono::milliseconds(1);
    options.heartbeatInterval = std::chrono::seconds(10);
    options.initialBackoff = std::chrono::milliseconds(5);
    options.maxBackoff = std::chrono::milliseconds(20);
    return options;
}

dcp::v1::ReportWorkerSnapshotRequest MakeSnapshot(std::uint64_t revision)
{
    dcp::v1::ReportWorkerSnapshotRequest request;
    request.set_endpoint("worker-a");
    request.set_worker_instance_id("instance-a");
    request.set_revision(revision);
    request.set_max_tasks(4);
    return request;
}

TEST(WorkerSnapshotReporterTest, PendingNotificationSkipsHeartbeatWait)
{
    std::atomic<int> reportCount{0};
    WorkerSnapshotReporter reporter(
        "worker-a", "instance-a", FastOptions(), []() { return MakeSnapshot(1); }, {},
        [&reportCount](const auto&, dcp::v1::ReportWorkerSnapshotResponse* response) {
            reportCount.fetch_add(1);
            response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        });
    ASSERT_TRUE(reporter.Start());

    reporter.Notify();

    EXPECT_TRUE(WaitUntil([&]() { return reportCount.load() == 1; }, std::chrono::milliseconds(200)));
    reporter.Stop();
}

TEST(WorkerSnapshotReporterTest, RetryReusesCapturedSnapshot)
{
    std::atomic<int> captureCount{0};
    std::mutex requestMutex;
    std::vector<std::string> serializedRequests;
    WorkerSnapshotReporter reporter(
        "worker-a", "instance-a", FastOptions(),
        [&captureCount]() { return MakeSnapshot(static_cast<std::uint64_t>(captureCount.fetch_add(1) + 1)); }, {},
        [&](const auto& request, dcp::v1::ReportWorkerSnapshotResponse* response) {
            std::lock_guard<std::mutex> lock(requestMutex);
            serializedRequests.push_back(request.SerializeAsString());
            response->mutable_status()->set_code(serializedRequests.size() == 1 ? dcp::v1::OPERATION_CODE_UNAVAILABLE
                                                                                : dcp::v1::OPERATION_CODE_OK);
        });
    ASSERT_TRUE(reporter.Start());
    reporter.Notify();
    ASSERT_TRUE(WaitUntil(
        [&]() {
            std::lock_guard<std::mutex> lock(requestMutex);
            return serializedRequests.size() >= 2;
        },
        std::chrono::milliseconds(300)));
    reporter.Stop();

    std::lock_guard<std::mutex> lock(requestMutex);
    ASSERT_GE(serializedRequests.size(), 2U);
    EXPECT_EQ(serializedRequests[0], serializedRequests[1]);
    EXPECT_EQ(1, captureCount.load());
}

TEST(WorkerSnapshotReporterTest, StopInterruptsMaximumBackoff)
{
    WorkerSnapshotReporterOptions options = FastOptions();
    options.initialBackoff = std::chrono::seconds(30);
    options.maxBackoff = std::chrono::seconds(30);
    std::atomic<int> reportCount{0};
    WorkerSnapshotReporter reporter(
        "worker-a", "instance-a", options, []() { return MakeSnapshot(1); }, {},
        [&reportCount](const auto&, dcp::v1::ReportWorkerSnapshotResponse* response) {
            reportCount.fetch_add(1);
            response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        });
    ASSERT_TRUE(reporter.Start());
    reporter.Notify();
    ASSERT_TRUE(WaitUntil([&]() { return reportCount.load() == 1; }, std::chrono::milliseconds(200)));

    const auto stopStartedAt = std::chrono::steady_clock::now();
    reporter.Stop();
    const auto stopElapsed = std::chrono::steady_clock::now() - stopStartedAt;

    EXPECT_LT(stopElapsed, std::chrono::milliseconds(200));
}

TEST(WorkerSnapshotReporterTest, NotFoundReregistersAndReplaysSameSnapshot)
{
    std::mutex requestMutex;
    std::vector<std::string> reportedRequests;
    std::atomic<int> registerCount{0};
    WorkerSnapshotReporter reporter(
        "worker-a", "instance-a", FastOptions(), []() { return MakeSnapshot(42); },
        [&registerCount](const dcp::v1::RegisterWorkerRequest& request, dcp::v1::RegisterWorkerResponse* response) {
            EXPECT_TRUE(request.only_if_absent());
            registerCount.fetch_add(1);
            response->set_code(0);
            response->set_disposition(dcp::v1::REGISTER_WORKER_DISPOSITION_ACCEPTED);
            response->set_master_epoch("master-new");
        },
        [&](const auto& request, dcp::v1::ReportWorkerSnapshotResponse* response) {
            std::lock_guard<std::mutex> lock(requestMutex);
            reportedRequests.push_back(request.SerializeAsString());
            response->mutable_status()->set_code(reportedRequests.size() == 1 ? dcp::v1::OPERATION_CODE_NOT_FOUND
                                                                              : dcp::v1::OPERATION_CODE_OK);
        });
    ASSERT_TRUE(reporter.Start());
    reporter.Notify();
    ASSERT_TRUE(WaitUntil(
        [&]() {
            std::lock_guard<std::mutex> lock(requestMutex);
            return reportedRequests.size() == 2;
        },
        std::chrono::milliseconds(300)));
    reporter.Stop();

    std::lock_guard<std::mutex> lock(requestMutex);
    EXPECT_EQ(1, registerCount.load());
    ASSERT_EQ(2U, reportedRequests.size());
    EXPECT_EQ(reportedRequests[0], reportedRequests[1]);
}

TEST(WorkerSnapshotReporterTest, InvalidSnapshotTriggersPermanentFailureWithoutRetry)
{
    std::atomic<int> reportCount{0};
    std::atomic<bool> permanentFailure{false};
    WorkerSnapshotReporter reporter(
        "worker-a", "instance-a", FastOptions(), []() { return MakeSnapshot(1); }, {},
        [&reportCount](const auto&, dcp::v1::ReportWorkerSnapshotResponse* response) {
            reportCount.fetch_add(1);
            response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT);
            response->mutable_status()->set_message("invalid");
        });
    reporter.SetPermanentFailureCallback([&permanentFailure](const std::string&) { permanentFailure.store(true); });
    ASSERT_TRUE(reporter.Start());
    reporter.Notify();
    EXPECT_TRUE(WaitUntil([&]() { return permanentFailure.load(); }, std::chrono::milliseconds(200)));
    reporter.Stop();
    EXPECT_EQ(1, reportCount.load());
}

TEST(WorkerSnapshotReporterTest, InvalidReplayTriggersPermanentFailureWithoutRetryLoop)
{
    std::atomic<int> reportCount{0};
    std::atomic<bool> permanentFailure{false};
    WorkerSnapshotReporter reporter(
        "worker-a", "instance-a", FastOptions(), []() { return MakeSnapshot(7); },
        [](const dcp::v1::RegisterWorkerRequest&, dcp::v1::RegisterWorkerResponse* response) {
            response->set_code(0);
            response->set_disposition(dcp::v1::REGISTER_WORKER_DISPOSITION_ACCEPTED);
        },
        [&reportCount](const auto&, dcp::v1::ReportWorkerSnapshotResponse* response) {
            const int currentReport = reportCount.fetch_add(1);
            response->mutable_status()->set_code(currentReport == 0 ? dcp::v1::OPERATION_CODE_NOT_FOUND
                                                                    : dcp::v1::OPERATION_CODE_INVALID_ARGUMENT);
        });
    reporter.SetPermanentFailureCallback([&permanentFailure](const std::string&) { permanentFailure.store(true); });
    ASSERT_TRUE(reporter.Start());
    reporter.Notify();
    EXPECT_TRUE(WaitUntil([&]() { return permanentFailure.load(); }, std::chrono::milliseconds(200)));
    reporter.Stop();
    EXPECT_EQ(2, reportCount.load());
}

}  // namespace
}  // namespace dcp

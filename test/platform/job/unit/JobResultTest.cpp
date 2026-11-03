#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "job/JobResult.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;
class JobResultTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-job-result-" + GenerateUuidV4());
        storage::FileStoreOptions options;
        options.directory = m_directory;
        options.maxTotalSize = 32;
        options.maxFileSize = 32;
        options.minFreeSize = 0;
        m_files = std::make_shared<storage::FileStore>(options);
    }
    void TearDown() override
    {
        m_files.reset();
        std::filesystem::remove_all(m_directory);
    }
    JobResult Finish(std::shared_ptr<JobResultReservation> reservation, std::string bytes)
    {
        auto received = reservation->Receive(bytes.size(), 32, std::chrono::steady_clock::now() + 2s);
        if (const auto* failure = std::get_if<JobResultReceiveFailure>(&received)) {
            throw std::runtime_error(failure->message);
        }
        auto receiver = std::get<payload::PayloadReceiver>(std::move(received));
        if (receiver.Write(bytes)) {
            throw std::runtime_error("测试结果写入失败");
        }
        return JobResult(reservation, std::get<payload::Payload>(receiver.Finish()));
    }
    std::filesystem::path m_directory;
    std::shared_ptr<storage::FileStore> m_files;
};
TEST_F(JobResultTest, HotSeatsAndBytesChooseColdWithoutWaitingAndZeroUsesNoSeat)
{
    JobResultResources resources(m_files, 1, 4);
    auto first = Finish(resources.CreateReservation(), "1234");
    auto cold = Finish(resources.CreateReservation(), "next");
    auto empty = Finish(resources.CreateReservation(), "");
    EXPECT_TRUE(first.IsMemory());
    EXPECT_FALSE(cold.IsMemory());
    EXPECT_TRUE(empty.IsMemory());
    EXPECT_EQ(resources.Snapshot().hotBytes, 4U);
    EXPECT_EQ(resources.Snapshot().hotEntries, 1U);
    EXPECT_EQ(resources.Snapshot().cold.usedSize, 4U);
    char bytes[4]{};
    std::size_t read = 0;
    std::string error;
    ASSERT_TRUE(cold.body.Read(0, bytes, sizeof(bytes), read, error));
    EXPECT_EQ(std::string(bytes, read), "next");
    first.Release();
    EXPECT_EQ(resources.Snapshot().hotBytes, 0U);
    EXPECT_TRUE(Finish(resources.CreateReservation(), "1234").IsMemory());
}
TEST_F(JobResultTest, FifthBodyUsesColdStorageAndReturningOneSeatAllowsTheNextHotBody)
{
    JobResultResources resources(m_files, 4, 16);
    std::vector<JobResult> hot;
    for (std::size_t index = 0; index < 4; ++index) {
        hot.push_back(Finish(resources.CreateReservation(), "body"));
        EXPECT_TRUE(hot.back().IsMemory());
    }
    auto fifth = Finish(resources.CreateReservation(), "cold");
    EXPECT_FALSE(fifth.IsMemory());
    EXPECT_EQ(resources.Snapshot().hotEntries, 4U);
    EXPECT_EQ(resources.Snapshot().hotBytes, 16U);
    EXPECT_EQ(resources.Snapshot().cold.usedSize, 4U);
    EXPECT_EQ(resources.Snapshot().waitingForStorage, 0U);
    hot.front().Release();
    auto next = Finish(resources.CreateReservation(), "next");
    EXPECT_TRUE(next.IsMemory());
    EXPECT_EQ(resources.Snapshot().hotEntries, 4U);
}

TEST_F(JobResultTest, ByteLimitChoosesColdEvenWhenAnotherHotSeatIsAvailable)
{
    JobResultResources resources(m_files, 4, 8);
    auto first = Finish(resources.CreateReservation(), "12345678");
    auto next = Finish(resources.CreateReservation(), "x");
    EXPECT_TRUE(first.IsMemory());
    EXPECT_FALSE(next.IsMemory());
    EXPECT_EQ(resources.Snapshot().hotEntries, 1U);
    EXPECT_EQ(resources.Snapshot().hotBytes, 8U);
}

TEST_F(JobResultTest, ClosedResourcesRejectNewTicketsButAllowPreviouslyAdmittedImmediateDelivery)
{
    for (std::size_t hotEntries : {0U, 1U}) {
        SCOPED_TRACE(hotEntries);
        JobResultResources resources(m_files, hotEntries, 8);
        auto admitted = resources.CreateReservation();
        resources.Close();
        auto rejected = resources.CreateReservation();
        auto result = Finish(admitted, "body");
        EXPECT_EQ(result.IsMemory(), hotEntries != 0);
        auto receive = rejected->Receive(4, 32, std::chrono::steady_clock::now() + 2s);
        ASSERT_TRUE(std::holds_alternative<JobResultReceiveFailure>(receive));
        EXPECT_EQ(std::get<JobResultReceiveFailure>(receive).code, ExecutionCode::kStopping);
        resources.Open();
        receive = rejected->Receive(4, 32, std::chrono::steady_clock::now() + 2s);
        ASSERT_TRUE(std::holds_alternative<JobResultReceiveFailure>(receive));
        EXPECT_EQ(std::get<JobResultReceiveFailure>(receive).code, ExecutionCode::kStopping);
        auto reopened = Finish(resources.CreateReservation(), "new");
        EXPECT_EQ(reopened.ByteSize(), 3U);
    }
}

TEST_F(JobResultTest, InvalidDeclaredLengthAndExpiredDeadlineDoNotAllocateOrClaimAReceiver)
{
    JobResultResources resources(m_files, 4, 16);
    auto oversized = resources.CreateReservation();
    auto rejected = oversized->Receive(5, 4, std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(std::holds_alternative<JobResultReceiveFailure>(rejected));
    EXPECT_EQ(std::get<JobResultReceiveFailure>(rejected).code, ExecutionCode::kInternal);
    EXPECT_FALSE(oversized->Received(5));
    auto expired = resources.CreateReservation();
    auto timedOut = expired->Receive(4, 4, std::chrono::steady_clock::now());
    ASSERT_TRUE(std::holds_alternative<JobResultReceiveFailure>(timedOut));
    EXPECT_EQ(std::get<JobResultReceiveFailure>(timedOut).code, ExecutionCode::kTimeout);
    EXPECT_FALSE(expired->Received(4));
    EXPECT_EQ(resources.Snapshot().hotBytes, 0U);
    EXPECT_EQ(resources.Snapshot().cold.usedSize, 0U);
}

TEST_F(JobResultTest, ColdStorageFailureRemovesTheWaiterAndAllowsTheNextResult)
{
    JobResultResources resources(m_files, 0, 0);
    // 平台允许本份长度，但已装配存储的单文件上限只有 32 字节；这是不可等待的存储错误。
    auto failed = resources.CreateReservation()->Receive(33, 64, std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(std::holds_alternative<JobResultReceiveFailure>(failed));
    EXPECT_EQ(std::get<JobResultReceiveFailure>(failed).code, ExecutionCode::kExecutionFailed);
    EXPECT_EQ(resources.Snapshot().waitingForStorage, 0U);
    EXPECT_EQ(resources.Snapshot().cold.usedSize, 0U);
    auto next = Finish(resources.CreateReservation(), "next");
    EXPECT_FALSE(next.IsMemory());
    EXPECT_EQ(resources.Snapshot().waitingForStorage, 0U);
    EXPECT_EQ(resources.Snapshot().cold.usedSize, 4U);
}
TEST_F(JobResultTest, ReceivingIsClaimedOnceAndShortBodyNeverBecomesAResult)
{
    JobResultResources resources(m_files, 1, 8);
    auto reservation = resources.CreateReservation();
    auto started = reservation->Receive(4, 8, std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(std::holds_alternative<payload::PayloadReceiver>(started));
    EXPECT_TRUE(reservation->Received(4));
    EXPECT_FALSE(reservation->Received(3));
    auto duplicate = reservation->Receive(4, 8, std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(std::holds_alternative<JobResultReceiveFailure>(duplicate));
    EXPECT_EQ(std::get<JobResultReceiveFailure>(duplicate).code, ExecutionCode::kInternal);
    auto receiver = std::get<payload::PayloadReceiver>(std::move(started));
    ASSERT_FALSE(receiver.Write("abc"));
    const auto finished = receiver.Finish();
    ASSERT_TRUE(std::holds_alternative<storage::FileFailure>(finished));
    EXPECT_EQ(std::get<storage::FileFailure>(finished).code, storage::FileCode::kInvalidArgument);
    EXPECT_EQ(resources.Snapshot().hotBytes, 4U);
}

TEST_F(JobResultTest, CoolingPreservesBytesAndReturnsHeatOnlyAfterCommittedFile)
{
    JobResultResources resources(m_files, 1, 8);
    auto result = Finish(resources.CreateReservation(), "payload");
    ASSERT_FALSE(result.Cool());
    EXPECT_FALSE(result.IsMemory());
    EXPECT_EQ(resources.Snapshot().hotBytes, 0U);
    EXPECT_EQ(resources.Snapshot().cold.usedSize, 7U);
    result.Release();
    EXPECT_EQ(resources.Snapshot().cold.usedSize, 0U);
}
TEST_F(JobResultTest, FailedCoolingKeepsTheOriginalBodyAndHeat)
{
    JobResultResources resources(m_files, 1, 32);
    auto cold = m_files->Reserve("occupied", 32);
    ASSERT_FALSE(cold);
    auto result = Finish(resources.CreateReservation(), "payload");
    ASSERT_TRUE(result.Cool());
    EXPECT_TRUE(result.IsMemory());
    EXPECT_EQ(result.MemoryBytes(), "payload");
    EXPECT_EQ(resources.Snapshot().hotBytes, 7U);
    EXPECT_TRUE(m_files->Release("occupied"));
    EXPECT_FALSE(result.Cool());
}
TEST_F(JobResultTest, StorageWaitUsesOriginalDeadlineAndCancelOrCloseWakesIt)
{
    JobResultResources resources(m_files, 0, 0);
    ASSERT_FALSE(m_files->Reserve("occupied", 32));
    auto timeout = resources.CreateReservation()->Receive(4, 32, std::chrono::steady_clock::now() + 20ms);
    EXPECT_EQ(std::get<JobResultReceiveFailure>(timeout).code, ExecutionCode::kTimeout);
    for (bool close : {false, true}) {
        auto reservation = resources.CreateReservation();
        auto waiting = std::async(std::launch::async, [&] {
            return reservation->Receive(4, 32, std::chrono::steady_clock::now() + 2s);
        });
        const auto deadline = std::chrono::steady_clock::now() + 1s;
        while (resources.Snapshot().waitingForStorage == 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        ASSERT_EQ(resources.Snapshot().waitingForStorage, 1U);
        if (close) {
            resources.Close();
        } else {
            reservation->Cancel(ExecutionCode::kCancelled);
        }
        ASSERT_EQ(waiting.wait_for(500ms), std::future_status::ready);
        EXPECT_EQ(
            std::get<JobResultReceiveFailure>(waiting.get()).code,
            close ? ExecutionCode::kStopping : ExecutionCode::kCancelled
        );
        EXPECT_EQ(resources.Snapshot().waitingForStorage, 0U);
    }
}
TEST_F(JobResultTest, ColdQueueDoesNotBypassTheHeadWhenALaterBodyWouldFit)
{
    JobResultResources resources(m_files, 0, 0);
    ASSERT_FALSE(m_files->Reserve("occupied", 24));
    const auto waitForCount = [&](std::size_t count) {
        const auto deadline = std::chrono::steady_clock::now() + 1s;
        while (resources.Snapshot().waitingForStorage != count && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        return resources.Snapshot().waitingForStorage == count;
    };
    auto first = resources.CreateReservation();
    auto head =
        std::async(std::launch::async, [&] { return first->Receive(16, 32, std::chrono::steady_clock::now() + 2s); });
    ASSERT_TRUE(waitForCount(1));
    auto second = resources.CreateReservation();
    auto tail =
        std::async(std::launch::async, [&] { return second->Receive(4, 32, std::chrono::steady_clock::now() + 2s); });
    ASSERT_TRUE(waitForCount(2));
    EXPECT_EQ(tail.wait_for(20ms), std::future_status::timeout);
    first->Cancel(ExecutionCode::kCancelled);
    ASSERT_EQ(head.wait_for(500ms), std::future_status::ready);
    EXPECT_EQ(std::get<JobResultReceiveFailure>(head.get()).code, ExecutionCode::kCancelled);
    ASSERT_EQ(tail.wait_for(500ms), std::future_status::ready);
    auto accepted = tail.get();
    EXPECT_TRUE(std::holds_alternative<payload::PayloadReceiver>(accepted));
    EXPECT_EQ(resources.Snapshot().waitingForStorage, 0U);
}

TEST_F(JobResultTest, CloseStopsBothTheHeadAndAWaitingNonHeadWithoutConsumingReleasedCapacity)
{
    JobResultResources resources(m_files, 0, 0);
    ASSERT_FALSE(m_files->Reserve("occupied", 32));
    const auto waitForCount = [&](std::size_t count) {
        const auto deadline = std::chrono::steady_clock::now() + 1s;
        while (resources.Snapshot().waitingForStorage != count && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        return resources.Snapshot().waitingForStorage == count;
    };
    auto first = resources.CreateReservation();
    auto head =
        std::async(std::launch::async, [&] { return first->Receive(16, 32, std::chrono::steady_clock::now() + 2s); });
    ASSERT_TRUE(waitForCount(1));
    auto second = resources.CreateReservation();
    auto tail =
        std::async(std::launch::async, [&] { return second->Receive(4, 32, std::chrono::steady_clock::now() + 2s); });
    ASSERT_TRUE(waitForCount(2));
    resources.Close();
    ASSERT_TRUE(m_files->Release("occupied"));
    ASSERT_EQ(head.wait_for(500ms), std::future_status::ready);
    ASSERT_EQ(tail.wait_for(500ms), std::future_status::ready);
    EXPECT_EQ(std::get<JobResultReceiveFailure>(head.get()).code, ExecutionCode::kStopping);
    EXPECT_EQ(std::get<JobResultReceiveFailure>(tail.get()).code, ExecutionCode::kStopping);
    EXPECT_EQ(resources.Snapshot().waitingForStorage, 0U);
    EXPECT_EQ(resources.Snapshot().cold.usedSize, 0U);
}

TEST_F(JobResultTest, CancelledReceiverKeepsHeatThroughTheFactoryTailAndForcesTheNextBodyCold)
{
    JobResultResources resources(m_files, 1, 8);
    auto reservation = resources.CreateReservation();
    // 与真实流角色相同：工厂捕获信用所有者，并持续到接收器实际退出后。
    std::function<JobResultReceive()> factory = [owner = reservation] {
        return owner->Receive(8, 32, std::chrono::steady_clock::now() + 2s);
    };
    auto started = factory();
    ASSERT_TRUE(std::holds_alternative<payload::PayloadReceiver>(started));
    std::optional<payload::PayloadReceiver> receiver(std::get<payload::PayloadReceiver>(std::move(started)));
    ASSERT_FALSE(receiver->Write("part"));
    reservation->Cancel(ExecutionCode::kCancelled);
    reservation.reset();
    EXPECT_EQ(resources.Snapshot().hotBytes, 8U);
    auto cold = Finish(resources.CreateReservation(), "next");
    EXPECT_FALSE(cold.IsMemory());
    EXPECT_EQ(resources.Snapshot().hotEntries, 1U);
    receiver.reset();
    EXPECT_EQ(resources.Snapshot().hotBytes, 8U);
    factory = {};
    EXPECT_EQ(resources.Snapshot().hotBytes, 0U);
    EXPECT_EQ(resources.Snapshot().hotEntries, 0U);
    EXPECT_TRUE(Finish(resources.CreateReservation(), "next").IsMemory());
}

TEST_F(JobResultTest, ResourceOwnerMayExitBeforeTheResultAndCancellationDoesNotReleaseLiveHeat)
{
    auto resources = std::make_unique<JobResultResources>(m_files, 1, 16);
    auto reservation = resources->CreateReservation();
    auto result = Finish(reservation, "payload");
    reservation->Cancel(ExecutionCode::kCancelled);
    EXPECT_EQ(resources->Snapshot().hotBytes, 7U);
    resources.reset();
    EXPECT_EQ(result.MemoryBytes(), "payload");
    result.Release();
}
}  // namespace
}  // namespace dcp

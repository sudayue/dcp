#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <variant>

#include <gtest/gtest.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "infra/identity/Uuid.h"
#include "job/JobResultStore.h"

namespace dcp {
namespace {
class JobResultStoreTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-result-" + GenerateUuidV4());
        m_options.directory = m_directory;
        m_options.maxTotalBytes = 1024;
        m_options.maxResultBytes = 1024;
        m_options.minFreeBytes = 0;
        m_options.maxDownloads = 2;
        m_store = std::make_unique<JobResultStore>(m_options);
    }
    void TearDown() override
    {
        if (std::filesystem::exists(m_directory)) {
            chmod(m_directory.c_str(), 0700);
        }
        m_store.reset();
        std::filesystem::remove_all(m_directory);
    }
    bool Publish(const std::string& jobId, const std::string& data, std::size_t budget = 1024)
    {
        if (m_store->Reserve(jobId, budget)) {
            return false;
        }
        return std::holds_alternative<payload::FilePublication>(m_store->Publish(jobId, data));
    }
    std::string Read(JobResultLease& lease)
    {
        std::string output(lease.Size(), '\0');
        std::size_t count = 0;
        std::string error;
        EXPECT_TRUE(lease.Read(0, output.data(), output.size(), count, error)) << error;
        EXPECT_EQ(count, output.size());
        return output;
    }
    std::filesystem::path PublishedPath() const
    {
        for (const auto& entry : std::filesystem::directory_iterator(m_directory)) {
            if (entry.path().extension() == ".bin") {
                return entry.path();
            }
        }
        return {};
    }
    std::filesystem::path m_directory;
    JobResultStoreOptions m_options;
    std::unique_ptr<JobResultStore> m_store;
};

TEST_F(JobResultStoreTest, BinaryBytesAndOffsetsRemainExactAfterAtomicPublication)
{
    const std::string data(
        "\0\xff\xfe\x7f"
        "abc\0",
        8
    );
    ASSERT_TRUE(Publish("job-a", data));
    EXPECT_EQ(m_store->UsedBytes(), data.size());
    EXPECT_EQ(m_store->Snapshot().reservedBytes, 0U);
    auto result = m_store->Acquire("job-a");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(result));
    auto& lease = std::get<JobResultLease>(result);
    EXPECT_EQ(Read(lease), data);
    std::array<char, 3> buffer{};
    std::size_t count = 0;
    std::string error;
    ASSERT_TRUE(lease.Read(1, buffer.data(), buffer.size(), count, error));
    EXPECT_EQ(std::string(buffer.data(), count), data.substr(1, 3));
}

TEST_F(JobResultStoreTest, ReservationsRejectCapacityBeforeExecutionAndNeverEvictExistingResult)
{
    ASSERT_FALSE(m_store->Reserve("pending", 800));
    EXPECT_EQ(m_store->Snapshot().reservedBytes, 800U);
    const auto failure = m_store->Reserve("second", 400);
    ASSERT_TRUE(failure);
    if (failure) {
        EXPECT_EQ(failure->code, ResultStoreCode::kCapacity);
    }
    EXPECT_TRUE(m_store->Release("pending"));
    ASSERT_TRUE(Publish("saved", std::string(800, 'x'), 800));
    EXPECT_TRUE(m_store->Reserve("second", 400));
    EXPECT_EQ(m_store->EntryCount(), 1U);
    EXPECT_TRUE(std::holds_alternative<JobResultLease>(m_store->Acquire("saved")));
}

TEST_F(JobResultStoreTest, RemovedLogicalEntryKeepsFileAndBytesUntilDownloadEnds)
{
    const std::string data(700, 'a');
    ASSERT_TRUE(Publish("job-a", data, 700));
    const auto path = PublishedPath();
    auto result = m_store->Acquire("job-a");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(result));
    {
        auto lease = std::move(std::get<JobResultLease>(result));
        EXPECT_TRUE(m_store->Release("job-a"));
        EXPECT_EQ(m_store->EntryCount(), 0U);
        EXPECT_EQ(m_store->UsedBytes(), data.size());
        EXPECT_TRUE(std::filesystem::exists(path));
        EXPECT_EQ(Read(lease), data);
        EXPECT_TRUE(m_store->Reserve("job-b", 400));
    }
    EXPECT_EQ(m_store->UsedBytes(), 0U);
    EXPECT_FALSE(std::filesystem::exists(path));
    EXPECT_FALSE(m_store->Reserve("job-b", 400));
}

TEST_F(JobResultStoreTest, DownloadsAreBoundedAndReleaseTheirPermit)
{
    ASSERT_TRUE(Publish("job-a", "bytes"));
    auto first = m_store->Acquire("job-a");
    auto second = m_store->Acquire("job-a");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(first));
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(second));
    const auto full = m_store->Acquire("job-a");
    ASSERT_TRUE(std::holds_alternative<ResultStoreFailure>(full));
    EXPECT_EQ(std::get<ResultStoreFailure>(full).code, ResultStoreCode::kCapacity);
    second = ResultStoreFailure{};
    EXPECT_TRUE(std::holds_alternative<JobResultLease>(m_store->Acquire("job-a")));
}

TEST_F(JobResultStoreTest, OversizedOrFailedWriteReleasesReservationWithoutSuccessfulResult)
{
    ASSERT_FALSE(m_store->Reserve("large", 3));
    EXPECT_TRUE(std::holds_alternative<ResultStoreFailure>(m_store->Publish("large", "four")));
    EXPECT_EQ(m_store->UsedBytes(), 0U);
    EXPECT_EQ(m_store->EntryCount(), 0U);
    ASSERT_FALSE(m_store->Reserve("denied", 20));
    ASSERT_EQ(chmod(m_directory.c_str(), 0500), 0);
    const auto published = m_store->Publish("denied", "bytes");
    EXPECT_EQ(chmod(m_directory.c_str(), 0700), 0);
    EXPECT_TRUE(std::holds_alternative<ResultStoreFailure>(published));
    EXPECT_EQ(m_store->UsedBytes(), 0U);
    EXPECT_FALSE(std::holds_alternative<JobResultLease>(m_store->Acquire("denied")));
}

TEST_F(JobResultStoreTest, IdentifiersNeverBecomePathsAndReleaseOnlyOwnedFiles)
{
    std::ofstream(m_directory / "user-data") << "keep";
    ASSERT_TRUE(Publish("../../user-data", "bytes"));
    EXPECT_TRUE(m_store->Release("../../user-data"));
    std::ifstream input(m_directory / "user-data");
    std::string value;
    input >> value;
    EXPECT_EQ(value, "keep");
}

TEST_F(JobResultStoreTest, EmptySuccessfulResultAndNotReadyAreDistinct)
{
    ASSERT_FALSE(m_store->Reserve("empty", 1));
    const auto before = m_store->Acquire("empty");
    ASSERT_TRUE(std::holds_alternative<ResultStoreFailure>(before));
    EXPECT_EQ(std::get<ResultStoreFailure>(before).code, ResultStoreCode::kNotReady);
    ASSERT_TRUE(std::holds_alternative<payload::FilePublication>(m_store->Publish("empty", "")));
    auto result = m_store->Acquire("empty");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(result));
    EXPECT_EQ(Read(std::get<JobResultLease>(result)), "");
    EXPECT_EQ(m_store->UsedBytes(), 0U);
}

TEST_F(JobResultStoreTest, DirectoryOwnerLivesUntilLastDownloadEvenAfterStoreDestruction)
{
    ASSERT_TRUE(Publish("job-a", "bytes"));
    auto result = m_store->Acquire("job-a");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(result));
    {
        auto lease = std::move(std::get<JobResultLease>(result));
        m_store.reset();
        EXPECT_THROW(JobResultStore{m_options}, std::runtime_error);
        EXPECT_EQ(Read(lease), "bytes");
    }
    EXPECT_NO_THROW(m_store = std::make_unique<JobResultStore>(m_options));
}

TEST_F(JobResultStoreTest, RestartCleansOnlyRecognizedOwnedOrphansAndRejectsConcurrentOwner)
{
    EXPECT_THROW(JobResultStore{m_options}, std::runtime_error);
    m_store.reset();
    const auto orphan = m_directory / ("Result-" + GenerateUuidV4() + ".bin");
    const auto temporary = m_directory / ("Result-" + GenerateUuidV4() + ".tmp");
    const auto unrelated = m_directory / "Result-user.bin";
    std::ofstream(orphan) << "old";
    std::ofstream(temporary) << "partial";
    std::ofstream(unrelated) << "keep";
    m_store = std::make_unique<JobResultStore>(m_options);
    EXPECT_FALSE(std::filesystem::exists(orphan));
    EXPECT_FALSE(std::filesystem::exists(temporary));
    EXPECT_TRUE(std::filesystem::exists(unrelated));
    EXPECT_EQ(m_store->EntryCount(), 0U);
}

TEST_F(JobResultStoreTest, DiskSafetyWatermarkRefusesReservation)
{
    m_store.reset();
    m_options.minFreeBytes = std::numeric_limits<std::size_t>::max();
    m_store = std::make_unique<JobResultStore>(m_options);
    const auto failure = m_store->Reserve("job-a", 100);
    ASSERT_TRUE(failure);
    if (failure) {
        EXPECT_EQ(failure->code, ResultStoreCode::kCapacity);
    }
    EXPECT_EQ(m_store->UsedBytes(), 0U);
}

TEST_F(JobResultStoreTest, FileDamageFailsReadingInsteadOfReturningTruncatedSuccess)
{
    ASSERT_TRUE(Publish("job-a", "original"));
    auto result = m_store->Acquire("job-a");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(result));
    std::filesystem::resize_file(PublishedPath(), 2);
    std::array<char, 8> buffer{};
    std::size_t count = 0;
    std::string error;
    EXPECT_FALSE(std::get<JobResultLease>(result).Read(0, buffer.data(), buffer.size(), count, error));
    EXPECT_LT(count, buffer.size());
    EXPECT_FALSE(error.empty());
    std::get<JobResultLease>(result).MarkDownloadFailed();
    EXPECT_EQ(m_store->Snapshot().downloadFailures, 1U);
    EXPECT_EQ(m_store->Snapshot().activeDownloads, 1U);
}
TEST_F(JobResultStoreTest, FailedPhysicalCleanupRetainsQuotaAndStopsNewAdmissionUntilRestart)
{
    ASSERT_TRUE(Publish("saved", "bytes"));
    const auto path = PublishedPath();
    ASSERT_EQ(chmod(m_directory.c_str(), 0500), 0);
    EXPECT_TRUE(m_store->Release("saved"));
    EXPECT_EQ(chmod(m_directory.c_str(), 0700), 0);
    EXPECT_TRUE(std::filesystem::exists(path));
    EXPECT_EQ(m_store->UsedBytes(), 5U);
    EXPECT_TRUE(m_store->Snapshot().cleanupFailed);
    EXPECT_EQ(m_store->Snapshot().cleanupFailures, 1U);
    const auto rejected = m_store->Reserve("new", 1);
    ASSERT_TRUE(rejected);
    if (rejected) {
        EXPECT_EQ(rejected->code, ResultStoreCode::kStorageError);
    }
    m_store.reset();
    m_store = std::make_unique<JobResultStore>(m_options);
    EXPECT_FALSE(std::filesystem::exists(path));
    EXPECT_FALSE(m_store->Reserve("new", 1));
}
TEST_F(JobResultStoreTest, RetainedSmallResultsDoNotExhaustLowFileDescriptorLimit)
{
    const auto child = fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        struct rlimit limit
        {
        };
        if (getrlimit(RLIMIT_NOFILE, &limit) != 0) {
            _exit(1);
        }
        limit.rlim_cur = std::min<rlim_t>(limit.rlim_max, 128);
        if (setrlimit(RLIMIT_NOFILE, &limit) != 0) {
            _exit(2);
        }
        try {
            for (int index = 0; index < 512; ++index) {
                if (!Publish("saved-" + std::to_string(index), "x", 1)) {
                    _exit(3);
                }
            }
            auto result = m_store->Acquire("saved-511");
            if (!std::holds_alternative<JobResultLease>(result)) {
                _exit(4);
            }
            char buffer = 0;
            std::size_t read = 0;
            std::string error;
            if (!std::get<JobResultLease>(result).Read(0, &buffer, 1, read, error) || buffer != 'x' || read != 1) {
                _exit(5);
            }
            _exit(0);
        } catch (...) {
            _exit(6);
        }
    }
    int status = 0;
    ASSERT_EQ(waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
}

}  // namespace
}  // namespace dcp

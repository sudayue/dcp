#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/spdlog.h>

#include "plugins/framework/input/InputSnapshotWriter.h"

namespace dcp::plugin {
namespace {
using execution_contract::PayloadEncoding;
class CapturedLogSink final : public spdlog::sinks::base_sink<std::mutex>
{
public:
    std::string Text()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return m_text;
    }

private:
    void sink_it_(const spdlog::details::log_msg& message) override
    {
        m_text.append(message.payload.data(), message.payload.size());
    }
    void flush_() override {}
    std::string m_text;
};

class CapturedLogger final
{
public:
    CapturedLogger()
        : m_sink(std::make_shared<CapturedLogSink>())
        , m_previous(spdlog::default_logger())
    {
        spdlog::set_default_logger(std::make_shared<spdlog::logger>("snapshot-test", m_sink));
    }
    ~CapturedLogger() { spdlog::set_default_logger(m_previous); }
    std::string Text() const { return m_sink->Text(); }

private:
    std::shared_ptr<CapturedLogSink> m_sink;
    std::shared_ptr<spdlog::logger> m_previous;
};

/** 完成日志仍属于当前写入的使用期；在此处保留记录，确定性验证在途正文也占队列额度。 */
class PausedWriteSink final : public spdlog::sinks::sink
{
public:
    void log(const spdlog::details::log_msg& message) override
    {
        if (message.level != spdlog::level::info) {
            return;
        }
        std::unique_lock<std::mutex> lock(m_mutex);
        m_entered = true;
        m_changed.notify_all();
        m_changed.wait(lock, [this] { return m_released; });
    }
    void flush() override {}
    void set_pattern(const std::string&) override {}
    void set_formatter(std::unique_ptr<spdlog::formatter>) override {}
    bool AwaitWrite(std::chrono::steady_clock::time_point deadline)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_until(lock, deadline, [this] { return m_entered; });
    }
    void Release()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_released = true;
        m_changed.notify_all();
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_changed;
    bool m_entered = false;
    bool m_released = false;
};

class PausedWriteLogger final
{
public:
    PausedWriteLogger()
        : m_previous(spdlog::default_logger())
        , m_sink(std::make_shared<PausedWriteSink>())
    {
        spdlog::set_default_logger(std::make_shared<spdlog::logger>("paused-snapshot-write", m_sink));
    }
    ~PausedWriteLogger()
    {
        m_sink->Release();
        spdlog::set_default_logger(m_previous);
    }
    PausedWriteSink& Sink() { return *m_sink; }

private:
    std::shared_ptr<spdlog::logger> m_previous;
    std::shared_ptr<PausedWriteSink> m_sink;
};

class SnapshotDirectory final
{
public:
    SnapshotDirectory()
        : m_path(
              std::filesystem::temp_directory_path() /
              ("dcp-snapshot-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))
          )
    {
        std::filesystem::create_directories(m_path);
    }
    ~SnapshotDirectory()
    {
        std::error_code ignored;
        std::filesystem::remove_all(m_path, ignored);
    }
    const std::filesystem::path& Path() const { return m_path; }

private:
    std::filesystem::path m_path;
};

bool AwaitFile(const std::filesystem::path& directory, const std::string& extension = ".json")
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        for (const auto& entry : std::filesystem::directory_iterator(directory)) {
            if (entry.path().extension() == extension && entry.path().filename().string().rfind("input-", 0) == 0) {
                return true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

TEST(InputSnapshotWriterTest, WritesOriginalBytesWithSafeFilenameAndStopsIdempotently)
{
    SnapshotDirectory directory;
    InputSnapshotOptions configuration;
    configuration.directory = directory.Path();
    InputSnapshotWriter writer(configuration);
    const std::string original = "{\n  \"NumThreads\": 4, \"freq\": 1000.000000\n}\n";
    ASSERT_TRUE(writer.TrySubmit("../../unsafe/request", original, PayloadEncoding::kJson));
    ASSERT_TRUE(AwaitFile(directory.Path()));
    ASSERT_TRUE(writer.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_TRUE(writer.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_FALSE(writer.TrySubmit("after-close", original, PayloadEncoding::kJson));
    std::size_t written = 0;
    for (const auto& entry : std::filesystem::directory_iterator(directory.Path())) {
        EXPECT_EQ(entry.path().extension(), ".json");
        EXPECT_EQ(entry.path().parent_path(), directory.Path());
        EXPECT_EQ(entry.path().filename().string().find("unsafe"), std::string::npos);
        std::ifstream stream(entry.path(), std::ios::binary);
        const std::string bytes{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
        EXPECT_EQ(bytes, original);
        ++written;
    }
    EXPECT_EQ(written, 1);
}

TEST(InputSnapshotWriterTest, OptionalSnapshotUsesOnlyUnprotectedProcessMemoryUntilActualIoTail)
{
    SnapshotDirectory directory;
    PausedWriteLogger logger;
    InputSnapshotOptions options;
    options.directory = directory.Path();
    options.memoryBudget = std::make_shared<memory::MemoryBudget>(2048, 1024);
    InputSnapshotWriter writer(options);
    ASSERT_TRUE(writer.TrySubmit("first", std::string(512, 'x'), PayloadEncoding::kBinary));
    const bool writing = logger.Sink().AwaitWrite(std::chrono::steady_clock::now() + std::chrono::seconds(1));
    if (!writing) {
        logger.Sink().Release();
    }
    ASSERT_TRUE(writing);
    EXPECT_GT(options.memoryBudget->Snapshot().usedBytes, 512U);
    EXPECT_FALSE(writer.TrySubmit("second", std::string(512, 'x'), PayloadEncoding::kBinary));
    EXPECT_LE(options.memoryBudget->Snapshot().peakBytes, 1024U);
    logger.Sink().Release();
    EXPECT_TRUE(writer.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_EQ(options.memoryBudget->Snapshot().usedBytes, 0U);
}

TEST(InputSnapshotWriterTest, SkipsOverBudgetAndDisabledRequestsWithoutFiles)
{
    SnapshotDirectory directory;
    InputSnapshotOptions configuration;
    configuration.directory = directory.Path();
    configuration.queueBytes = 512;
    {
        InputSnapshotWriter writer(configuration);
        EXPECT_FALSE(writer.TrySubmit("too-large", std::string(512, 'x'), PayloadEncoding::kJson));
        EXPECT_TRUE(writer.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    }
    configuration.enabled = false;
    {
        InputSnapshotWriter writer(configuration);
        EXPECT_FALSE(writer.TrySubmit("disabled", "{}", PayloadEncoding::kJson));
        EXPECT_TRUE(writer.Drain(std::chrono::steady_clock::now()));
    }
    EXPECT_TRUE(std::filesystem::is_empty(directory.Path()));
}

TEST(InputSnapshotWriterTest, ActiveSnapshotContinuesToOccupyQueueBudget)
{
    SnapshotDirectory directory;
    InputSnapshotOptions configuration;
    configuration.directory = directory.Path();
    configuration.queueBytes = 1024;
    InputSnapshotWriter writer(configuration);
    // Logger 先于 writer 析构并释放门闩，断言提前返回也不会留下等待自身的写入线程。
    PausedWriteLogger logger;
    EXPECT_FALSE(writer.TrySubmit("unspecified", "{}", PayloadEncoding::kUnspecified));
    ASSERT_TRUE(writer.TrySubmit("first", std::string(600, 'a'), PayloadEncoding::kJson));
    ASSERT_TRUE(logger.Sink().AwaitWrite(std::chrono::steady_clock::now() + std::chrono::seconds(2)));
    EXPECT_FALSE(writer.TrySubmit("second", std::string(600, 'b'), PayloadEncoding::kJson));
    logger.Sink().Release();
    EXPECT_TRUE(writer.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST(InputSnapshotWriterTest, IoFailureIsContainedAndQueueCanDrain)
{
    CapturedLogger captured;
    SnapshotDirectory directory;
    const auto blockedPath = directory.Path() / "ordinary-file";
    std::ofstream(blockedPath) << "already a file";
    InputSnapshotOptions configuration;
    configuration.directory = blockedPath;
    InputSnapshotWriter writer(configuration);
    EXPECT_TRUE(writer.TrySubmit("cannot-create-directory", "{}", PayloadEncoding::kJson));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (captured.Text().find("异步正文快照写入失败") == std::string::npos &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_NE(captured.Text().find("异步正文快照写入失败"), std::string::npos);
    EXPECT_TRUE(writer.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_TRUE(std::filesystem::is_regular_file(blockedPath));
}

TEST(InputSnapshotWriterTest, RemovesExpiredOwnedFilesAndKeepsUnrelatedFiles)
{
    SnapshotDirectory directory;
    const auto expiredPath = directory.Path() / ("input-" + std::string(64, 'a') + "-1-1.json");
    const auto unrelatedPath = directory.Path() / "unrelated.txt";
    std::ofstream(expiredPath) << std::string(512, 'x');
    std::ofstream(unrelatedPath) << "keep";
    std::filesystem::last_write_time(
        expiredPath, std::filesystem::file_time_type::clock::now() - std::chrono::hours(2)
    );
    InputSnapshotOptions configuration;
    configuration.directory = directory.Path();
    configuration.diskBytes = 128;
    InputSnapshotWriter writer(configuration);
    ASSERT_TRUE(writer.TrySubmit("within-disk", "{\"freq\":1000}", PayloadEncoding::kJson));
    // 过期文件可能在 worker 清理前仍存在，等实际清理完成才能证明 IO 行为。
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::filesystem::exists(expiredPath) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_FALSE(std::filesystem::exists(expiredPath));
    EXPECT_TRUE(AwaitFile(directory.Path()));
    EXPECT_TRUE(writer.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_TRUE(std::filesystem::exists(unrelatedPath));
    std::uintmax_t totalBytes = 0;
    for (const auto& entry : std::filesystem::directory_iterator(directory.Path())) {
        if (entry.path().extension() == ".json") {
            totalBytes += entry.file_size();
        }
    }
    EXPECT_LE(totalBytes, configuration.diskBytes);
}

TEST(InputSnapshotWriterTest, CleanupKeepsLookalikeNamesAndSymbolicLinks)
{
    SnapshotDirectory directory;
    const std::string digest(64, 'a');
    const std::vector<std::string> unrelatedNames{
        "input-" + std::string(63, 'a') + "-1-1.json",
        "input-" + std::string(65, 'a') + "-1-1.json",
        "input-" + std::string(64, 'A') + "-1-1.json",
        "input-" + digest + "--1.json",
        "input-" + digest + "-1-.json",
        "input-" + digest + "-x-1.json",
        "input-" + digest + "-1-x.json",
        "input-" + digest + "-1-1.txt"
    };
    const auto expiredTime = std::filesystem::file_time_type::clock::now() - std::chrono::hours(2);
    for (const auto& name : unrelatedNames) {
        const auto path = directory.Path() / name;
        std::ofstream(path) << "keep";
        std::filesystem::last_write_time(path, expiredTime);
    }
    const auto symlinkPath = directory.Path() / ("input-" + std::string(64, 'b') + "-1-1.json");
    std::filesystem::create_symlink(directory.Path() / unrelatedNames.front(), symlinkPath);
    const auto ownedPath = directory.Path() / ("input-" + std::string(64, 'c') + "-1-1.json");
    std::ofstream(ownedPath) << "expired";
    std::filesystem::last_write_time(ownedPath, expiredTime);
    InputSnapshotOptions options;
    options.directory = directory.Path();
    InputSnapshotWriter writer(options);
    ASSERT_TRUE(writer.TrySubmit("cleanup-layout", "{}", PayloadEncoding::kJson));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::filesystem::exists(ownedPath) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_FALSE(std::filesystem::exists(ownedPath));
    ASSERT_TRUE(writer.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    for (const auto& name : unrelatedNames) {
        EXPECT_TRUE(std::filesystem::is_regular_file(directory.Path() / name)) << name;
    }
    EXPECT_TRUE(std::filesystem::is_symlink(symlinkPath));
}

TEST(InputSnapshotWriterTest, EvictsOldestOwnedFileToRespectDiskQuota)
{
    SnapshotDirectory directory;
    const auto oldPath = directory.Path() / ("input-" + std::string(64, 'b') + "-1-1.json");
    std::ofstream(oldPath) << std::string(120, 'x');
    std::filesystem::last_write_time(oldPath, std::filesystem::file_time_type::clock::now() - std::chrono::minutes(1));
    InputSnapshotOptions configuration;
    configuration.directory = directory.Path();
    configuration.diskBytes = 128;
    InputSnapshotWriter writer(configuration);
    ASSERT_TRUE(writer.TrySubmit("new", "{\"freq\":1000}", PayloadEncoding::kJson));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::filesystem::exists(oldPath) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_FALSE(std::filesystem::exists(oldPath));
    EXPECT_TRUE(AwaitFile(directory.Path()));
    EXPECT_TRUE(writer.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST(InputSnapshotWriterTest, CleansExpiredSnapshotsWhileIdleWithoutAnotherSubmission)
{
    SnapshotDirectory directory;
    InputSnapshotOptions configuration;
    configuration.directory = directory.Path();
    configuration.retention = std::chrono::seconds(1);
    InputSnapshotWriter writer(configuration);
    ASSERT_TRUE(writer.TrySubmit("last-request", "{}", PayloadEncoding::kJson));
    ASSERT_TRUE(AwaitFile(directory.Path()));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!std::filesystem::is_empty(directory.Path()) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(std::filesystem::is_empty(directory.Path()));
    EXPECT_TRUE(writer.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST(InputSnapshotWriterTest, PreservesOwnedProtobufAndBinaryBytesIncludingNull)
{
    for (const auto encoding : {PayloadEncoding::kProtobuf, PayloadEncoding::kBinary}) {
        SnapshotDirectory directory;
        InputSnapshotOptions options;
        options.directory = directory.Path();
        InputSnapshotWriter writer(options);
        const std::string original{"a\0b\xff", 4};
        auto input = original;
        ASSERT_TRUE(writer.TrySubmit("binary-request", input, encoding));
        input.assign("已修改调用者正文");
        const std::string extension = encoding == PayloadEncoding::kProtobuf ? ".pb" : ".bin";
        ASSERT_TRUE(AwaitFile(directory.Path(), extension));
        ASSERT_TRUE(writer.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
        for (const auto& entry : std::filesystem::directory_iterator(directory.Path())) {
            EXPECT_EQ(entry.path().extension(), extension);
            std::ifstream stream(entry.path(), std::ios::binary);
            const std::string bytes{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
            EXPECT_EQ(bytes, original);
        }
    }
}

TEST(InputSnapshotWriterTest, RejectsUnknownEncodingAndPreservesActiveWriteOnDrainTimeout)
{
    SnapshotDirectory directory;
    InputSnapshotOptions options;
    options.directory = directory.Path();
    InputSnapshotWriter writer(options);
    PausedWriteLogger logger;
    EXPECT_FALSE(writer.TrySubmit("unknown", "{}", static_cast<PayloadEncoding>(999)));
    ASSERT_TRUE(writer.TrySubmit("active", "{}", PayloadEncoding::kJson));
    ASSERT_TRUE(logger.Sink().AwaitWrite(std::chrono::steady_clock::now() + std::chrono::seconds(2)));
    ASSERT_TRUE(writer.TrySubmit("pending", "{\"discard\":true}", PayloadEncoding::kJson));
    EXPECT_FALSE(writer.Drain(std::chrono::steady_clock::now()));
    EXPECT_FALSE(writer.TrySubmit("closed", "{}", PayloadEncoding::kJson));
    logger.Sink().Release();
    EXPECT_TRUE(writer.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_EQ(
        std::distance(std::filesystem::directory_iterator(directory.Path()), std::filesystem::directory_iterator{}), 1
    );
}
}  // namespace
}  // namespace dcp::plugin

#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include "infra/file/UniqueFileDescriptor.h"
#include "infra/identity/Uuid.h"
#include "infra/process/ConsoleCapture.h"

namespace dcp::process {
namespace {
class ManagedProcessTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-console-" + GenerateUuidV4());
        std::filesystem::create_directory(m_directory);
    }
    void TearDown() override { std::filesystem::remove_all(m_directory); }
    std::filesystem::path m_directory;
};

std::string Read(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void Output(int descriptor, const std::string& bytes)
{
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto count = ::write(descriptor, bytes.data() + offset, bytes.size() - offset);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            throw std::runtime_error("测试 console 写入失败");
        }
        offset += static_cast<std::size_t>(count);
    }
}

TEST_F(ManagedProcessTest, PreservesBinaryBytesAndRotatesWithoutDependingOnLines)
{
    const auto path = m_directory / "console.log";
    const std::string bytes("a\0bcdefghijklmnop", 17);
    {
        ConsoleCapture capture(path, 8, 2);
        Output(STDOUT_FILENO, bytes);
        Output(STDERR_FILENO, "尾");
    }
    EXPECT_EQ(Read(path.string() + ".2"), bytes.substr(0, 8));
    EXPECT_EQ(Read(path.string() + ".1"), bytes.substr(8, 8));
    EXPECT_EQ(Read(path), bytes.substr(16) + "尾");
    EXPECT_LE(std::filesystem::file_size(path), 8U);
}

TEST_F(ManagedProcessTest, RejectsInvalidPolicyAndSymlinkBeforeReplacingStandardDescriptors)
{
    const auto path = m_directory / "console.log";
    EXPECT_THROW(ConsoleCapture(path, 0, 2), std::invalid_argument);
    EXPECT_THROW(ConsoleCapture(path, 8, 0), std::invalid_argument);
    std::filesystem::create_symlink(m_directory / "external", path);
    EXPECT_THROW(ConsoleCapture(path, 8, 2), std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(m_directory / "external"));
}

TEST_F(ManagedProcessTest, RestoresStreamsAndClosesPipeWhenDescriptorDuplicationFails)
{
    const auto path = m_directory / "console.log";
    for (const std::size_t available : {2U, 3U}) {
        SCOPED_TRACE(available);
        EXPECT_EXIT(
            {
                rlimit limit{};
                if (::getrlimit(RLIMIT_NOFILE, &limit) != 0) {
                    ::_exit(1);
                }
                limit.rlim_cur = std::min<rlim_t>(limit.rlim_cur, 64);
                if (::setrlimit(RLIMIT_NOFILE, &limit) != 0) {
                    ::_exit(2);
                }
                struct stat originalOut
                {
                };
                struct stat originalErr
                {
                };
                if (::fstat(STDOUT_FILENO, &originalOut) != 0 || ::fstat(STDERR_FILENO, &originalErr) != 0) {
                    ::_exit(3);
                }
                std::vector<dcp::file::UniqueFileDescriptor> occupied;
                while (true) {
                    dcp::file::UniqueFileDescriptor descriptor(::open("/dev/null", O_RDONLY | O_CLOEXEC));
                    if (descriptor.Get() < 0) {
                        break;
                    }
                    occupied.push_back(std::move(descriptor));
                }
                if (occupied.size() < available) {
                    ::_exit(4);
                }
                // 两空位覆盖 stdout 复制失败，三空位覆盖 stdout 已备份而 stderr 复制失败。
                for (std::size_t index = 0; index < available; ++index) {
                    occupied.pop_back();
                }
                bool rejected = false;
                try {
                    dcp::process::ConsoleCapture capture(path, 8, 2);
                } catch (const std::runtime_error&) {
                    rejected = true;
                }
                if (!rejected) {
                    ::_exit(5);
                }
                struct stat restoredOut
                {
                };
                struct stat restoredErr
                {
                };
                if (::fstat(STDOUT_FILENO, &restoredOut) != 0 || ::fstat(STDERR_FILENO, &restoredErr) != 0 ||
                    originalOut.st_dev != restoredOut.st_dev || originalOut.st_ino != restoredOut.st_ino ||
                    originalErr.st_dev != restoredErr.st_dev || originalErr.st_ino != restoredErr.st_ino) {
                    ::_exit(6);
                }
                for (std::size_t index = 0; index < available; ++index) {
                    dcp::file::UniqueFileDescriptor descriptor(::open("/dev/null", O_RDONLY | O_CLOEXEC));
                    if (descriptor.Get() < 0) {
                        ::_exit(7);
                    }
                    occupied.push_back(std::move(descriptor));
                }
                ::_exit(0);
            },
            ::testing::ExitedWithCode(0), ""
        );
    }
}
}  // namespace
}  // namespace dcp::process

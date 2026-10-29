#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>
#include <unistd.h>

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
}  // namespace
}  // namespace dcp::process

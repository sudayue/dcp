#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <string>

#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include "infra/file/UniqueFileDescriptor.h"
#include "infra/process/StartupReadiness.h"

namespace dcp::process {
namespace {
class ReadyEnvironment final
{
public:
    explicit ReadyEnvironment(const char* value)
    {
        if (const auto* previous = std::getenv("DCP_READY_FD")) {
            m_previous = previous;
        }
        const int result = value ? ::setenv("DCP_READY_FD", value, 1) : ::unsetenv("DCP_READY_FD");
        if (result != 0) {
            throw std::runtime_error("测试无法设置启动观察环境");
        }
    }
    ~ReadyEnvironment()
    {
        if (m_previous) {
            static_cast<void>(::setenv("DCP_READY_FD", m_previous->c_str(), 1));
        } else {
            static_cast<void>(::unsetenv("DCP_READY_FD"));
        }
    }
    ReadyEnvironment(const ReadyEnvironment&) = delete;
    ReadyEnvironment& operator=(const ReadyEnvironment&) = delete;

private:
    std::optional<std::string> m_previous;
};

TEST(StartupReadinessTest, MissingEnvironmentKeepsNormalProcessBehavior)
{
    ReadyEnvironment environment(nullptr);
    StartupReadiness readiness;
    EXPECT_FALSE(readiness.Enabled());
    EXPECT_NO_THROW(readiness.Notify());
}

TEST(StartupReadinessTest, WritesOneReadyLineAndClosesTheInheritedPipe)
{
    std::array<int, 2> descriptors{};
    ASSERT_EQ(::pipe(descriptors.data()), 0);
    file::UniqueFileDescriptor readEnd(descriptors[0]);
    const auto descriptorText = std::to_string(descriptors[1]);
    ReadyEnvironment environment(descriptorText.c_str());
    StartupReadiness readiness;
    EXPECT_TRUE(readiness.Enabled());
    EXPECT_NE(::fcntl(descriptors[1], F_GETFD) & FD_CLOEXEC, 0);
    readiness.Notify();
    EXPECT_FALSE(readiness.Enabled());
    EXPECT_NO_THROW(readiness.Notify());
    std::array<char, 6> body{};
    ASSERT_EQ(::read(readEnd.Get(), body.data(), body.size()), 6);
    EXPECT_EQ(std::string(body.data(), body.size()), "READY\n");
    EXPECT_EQ(::read(readEnd.Get(), body.data(), body.size()), 0);
}

TEST(StartupReadinessTest, RejectsInvalidDescriptorsAndReadOnlyPipes)
{
    for (const auto* value : {"", "invalid", "2", "999999999999999999999999", "60000"}) {
        ReadyEnvironment environment(value);
        EXPECT_THROW(StartupReadiness readiness, std::invalid_argument);
    }
    std::array<int, 2> descriptors{};
    ASSERT_EQ(::pipe(descriptors.data()), 0);
    file::UniqueFileDescriptor readEnd(descriptors[0]);
    file::UniqueFileDescriptor writeEnd(descriptors[1]);
    const auto descriptorText = std::to_string(readEnd.Get());
    ReadyEnvironment environment(descriptorText.c_str());
    EXPECT_THROW(StartupReadiness readiness, std::invalid_argument);
}

TEST(StartupReadinessTest, ClosedObserverReturnsFailureWithoutSigpipeTermination)
{
    std::array<int, 2> descriptors{};
    ASSERT_EQ(::pipe(descriptors.data()), 0);
    ASSERT_EQ(::close(descriptors[0]), 0);
    const auto descriptorText = std::to_string(descriptors[1]);
    ReadyEnvironment environment(descriptorText.c_str());
    StartupReadiness readiness;
    EXPECT_THROW(readiness.Notify(), std::runtime_error);
    EXPECT_FALSE(readiness.Enabled());
}

TEST(StartupReadinessTest, RejectsNonPipeWithoutTakingOwnership)
{
    file::UniqueFileDescriptor descriptor(::open("/dev/null", O_WRONLY));
    ASSERT_GE(descriptor.Get(), 3);
    const auto text = std::to_string(descriptor.Get());
    ReadyEnvironment environment(text.c_str());
    EXPECT_THROW(StartupReadiness readiness, std::invalid_argument);
    EXPECT_GE(::fcntl(descriptor.Get(), F_GETFD), 0);
}

TEST(StartupReadinessTest, FullObserverPipeFailsWithoutBlocking)
{
    std::array<int, 2> descriptors{};
    ASSERT_EQ(::pipe(descriptors.data()), 0);
    file::UniqueFileDescriptor readEnd(descriptors[0]);
    const auto text = std::to_string(descriptors[1]);
    ReadyEnvironment environment(text.c_str());
    StartupReadiness readiness;
    std::array<char, 4096> bytes{};
    while (::write(descriptors[1], bytes.data(), bytes.size()) > 0) {
    }
    ASSERT_EQ(errno, EAGAIN);
    const auto started = std::chrono::steady_clock::now();
    EXPECT_THROW(readiness.Notify(), std::runtime_error);
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(1));
    EXPECT_FALSE(readiness.Enabled());
}
}  // namespace
}  // namespace dcp::process

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "infra/crypto/Sha256.h"
#include "infra/file/UniqueFileDescriptor.h"
#include "infra/identity/Uuid.h"
#include "infra/process/ConsoleCapture.h"
#include "infra/process/ManagedProcess.h"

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

bool AuthorizeProcess(const std::string& address, const std::string& generation)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        file::UniqueFileDescriptor connection(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
        if (connection.Get() < 0) {
            return false;
        }
        sockaddr_un endpoint{};
        endpoint.sun_family = AF_UNIX;
        std::memcpy(endpoint.sun_path + 1, address.data() + 1, address.size() - 1);
        if (::connect(
                connection.Get(), reinterpret_cast<const sockaddr*>(&endpoint),
                static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + address.size())
            ) != 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        const timeval timeout{1, 0};
        if (::setsockopt(connection.Get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
            ::setsockopt(connection.Get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0) {
            return false;
        }
        const auto request =
            nlohmann::json{{"version", 1}, {"generation_id", generation}, {"operation", "activate"}}.dump() + "\n";
        std::size_t offset = 0;
        while (offset < request.size()) {
            const auto sent = ::send(connection.Get(), request.data() + offset, request.size() - offset, MSG_NOSIGNAL);
            if (sent < 0 && errno == EINTR) {
                continue;
            }
            if (sent <= 0) {
                return false;
            }
            offset += static_cast<std::size_t>(sent);
        }
        std::string reply;
        std::array<char, 1024> buffer{};
        while (reply.find('\n') == std::string::npos && reply.size() < 64 * 1024) {
            const auto count = ::recv(connection.Get(), buffer.data(), buffer.size(), 0);
            if (count < 0 && errno == EINTR) {
                continue;
            }
            if (count <= 0) {
                return false;
            }
            reply.append(buffer.data(), static_cast<std::size_t>(count));
        }
        return nlohmann::json::parse(reply).at("ok") == true;
    }
    return false;
}

enum class DescriptionOutcome
{
    kAccepted,
    kRejected
};

// 仅在 EXPECT_EXIT 子进程内运行，隔离受管构造所需的 cwd、环境变量和 console 重定向。
int ExerciseManagedDescription(
    const std::filesystem::path& directory, std::optional<std::string_view> declaredName, DescriptionOutcome outcome
)
{
    try {
        std::filesystem::current_path(directory);
        const auto generation = GenerateUuidV4();
        const auto run = directory / generation;
        std::filesystem::create_directory(run);
        const auto snapshot = run / "config.yaml";
        const std::string configuration = "instance_name: configured-name\n";
        std::ofstream(snapshot) << configuration;
        auto boot = Read("/proc/sys/kernel/random/boot_id");
        while (!boot.empty() && (boot.back() == '\n' || boot.back() == '\r')) {
            boot.pop_back();
        }
        const auto address = "@dcp-description-" + generation;
        const nlohmann::json launch{
            {"version", 1},
            {"prefix", directory.string()},
            {"generation_id", generation},
            {"name", "configured-name"},
            {"kind", "plugin"},
            {"boot_id", boot},
            {"control", address},
            {"console", (run / "console.log").string()},
            {"source_config", (directory / "original.yaml").string()},
            {"config_sha256", crypto::Sha256::Calculate(configuration)}
        };
        const auto launchPath = run / "launch.json";
        std::ofstream(launchPath) << launch.dump();
        if (::setenv("DCP_MANAGED_LAUNCH", launchPath.c_str(), 1) != 0) {
            return 1;
        }
        auto authorizer = std::async(std::launch::async, [&] {
            if (!AuthorizeProcess(address, generation)) {
                // 握手失败必须有界结束测试子进程，不能等待正式构造的 120 秒授权期限。
                ::_exit(2);
            }
        });
        ManagedProcess process(snapshot);
        authorizer.get();
        // 此字段刻意与启动名不同，验证 infra 不再解释插件的领域描述。
        const nlohmann::json description{{"instance_name", "description-only-name"}, {"custom_field", 7}};
        bool rejected = false;
        try {
            process.Describe(description, declaredName);
        } catch (const std::invalid_argument& error) {
            rejected = true;
            if (std::string_view(error.what()).find("声明名称与启动记录不一致") == std::string_view::npos) {
                return 3;
            }
        }
        const auto record = nlohmann::json::parse(Read(run / "process.json"));
        if (outcome == DescriptionOutcome::kRejected) {
            if (!rejected || record.at("phase") != "waiting" || !record.at("description").empty()) {
                return 4;
            }
        } else if (rejected || record.at("phase") != "initializing" || record.at("description") != description) {
            return 5;
        }
        process.Finish(0);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "受管描述测试失败：" << error.what() << '\n';
        return 6;
    }
}

TEST_F(ManagedProcessTest, AcceptsMatchingDeclaredNameIndependentlyOfBusinessDescription)
{
    EXPECT_EXIT(
        { ::_exit(ExerciseManagedDescription(m_directory, "configured-name", DescriptionOutcome::kAccepted)); },
        ::testing::ExitedWithCode(0), ""
    );
}

TEST_F(ManagedProcessTest, RejectsMismatchedDeclaredNameBeforePublishingDescription)
{
    EXPECT_EXIT(
        { ::_exit(ExerciseManagedDescription(m_directory, "different-name", DescriptionOutcome::kRejected)); },
        ::testing::ExitedWithCode(0), ""
    );
}

TEST_F(ManagedProcessTest, AcceptsBusinessDescriptionWithoutDeclaredName)
{
    EXPECT_EXIT(
        { ::_exit(ExerciseManagedDescription(m_directory, std::nullopt, DescriptionOutcome::kAccepted)); },
        ::testing::ExitedWithCode(0), ""
    );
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

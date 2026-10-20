/**
 * @file UuidTest.cpp
 * @brief 进程实例 UUID 校验测试
 */

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "infra/file/UniqueFileDescriptor.h"
#include "infra/identity/Uuid.h"

namespace dcp {
namespace {

enum class EntropyFault
{
    kPrimaryOnly,
    kAllSources
};

void RestrictEntropy(EntropyFault fault)
{
    std::vector<sock_filter> filter{
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_getrandom, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EIO),
    };
    if (fault == EntropyFault::kAllSources) {
        const auto rejectOpen = [&](std::uint32_t number) {
            filter.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, number, 0, 1));
            filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EIO));
        };
#ifdef SYS_open
        rejectOpen(SYS_open);
#endif
        rejectOpen(SYS_openat);
#ifdef SYS_openat2
        rejectOpen(SYS_openat2);
#endif
    }
    filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    sock_fprog program{static_cast<unsigned short>(filter.size()), filter.data()};
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || ::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) != 0) {
        ::_exit(2);
    }
}

void VerifyInitialEntropyFailure()
{
    RestrictEntropy(EntropyFault::kAllSources);
    // 失败的函数静态初始化必须可重试，不能把未初始化数据发布成根种子或永远等待。
    for (int attempt = 0; attempt < 2; ++attempt) {
        try {
            static_cast<void>(GenerateUuidV4());
            ::_exit(3);
        } catch (const std::system_error& error) {
            if (std::string(error.what()).find("UUID 根种子的系统随机源均不可用") == std::string::npos) {
                ::_exit(4);
            }
        }
    }
    ::_exit(0);
}

void VerifyWarmConcurrentGenerators()
{
    static_cast<void>(GenerateUuidV4());
    RestrictEntropy(EntropyFault::kAllSources);
    std::array<bool, 8> valid{};
    std::vector<std::thread> threads;
    for (std::size_t index = 0; index < valid.size(); ++index) {
        threads.emplace_back([&valid, index] {
            // 新线程继承拒绝策略；首次派生不得再读取 getrandom 或设备。
            const auto first = GenerateUuidV4();
            const auto second = GenerateUuidV4();
            valid[index] = IsValidUuid(first) && IsValidUuid(second) && first != second;
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    for (const bool current : valid) {
        if (!current) {
            ::_exit(3);
        }
    }
    if (!IsValidUuid(GenerateUuidV4())) {
        ::_exit(4);
    }
    ::_exit(0);
}

void VerifyForkDerivation()
{
    static_cast<void>(GenerateUuidV4());
    RestrictEntropy(EntropyFault::kAllSources);
    std::array<int, 2> descriptors{};
    if (::pipe(descriptors.data()) != 0) {
        ::_exit(3);
    }
    file::UniqueFileDescriptor reader(descriptors[0]);
    file::UniqueFileDescriptor writer(descriptors[1]);
    const auto child = ::fork();
    if (child < 0) {
        ::_exit(4);
    }
    if (child == 0) {
        reader.Close();
        const auto value = GenerateUuidV4();
        const auto count = ::write(writer.Get(), value.data(), value.size());
        ::_exit(count == static_cast<ssize_t>(value.size()) ? 0 : 5);
    }
    writer.Close();
    const auto parentNext = GenerateUuidV4();
    std::string childNext(36, '\0');
    std::size_t received = 0;
    while (received < childNext.size()) {
        const auto count = ::read(reader.Get(), childNext.data() + received, childNext.size() - received);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            ::_exit(6);
        }
        received += static_cast<std::size_t>(count);
    }
    int status = 0;
    pid_t waited;
    do {
        waited = ::waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    // 对比同一份已复制引擎的下一值，直接回归 fork 后重播父序列，而非以样本去重宣称无碰撞。
    if (waited != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0 || !IsValidUuid(childNext) ||
        childNext == parentNext) {
        ::_exit(7);
    }
    ::_exit(0);
}

TEST(UuidDeathTest, PrimaryEntropyFailureUsesTheDeviceFallback)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    ASSERT_EXIT(
        {
            RestrictEntropy(EntropyFault::kPrimaryOnly);
            ::_exit(IsValidUuid(GenerateUuidV4()) ? 0 : 3);
        },
        ::testing::ExitedWithCode(0), ""
    );
}

TEST(UuidDeathTest, InitialFailureOfBothSourcesDoesNotPublishAnUninitializedSeed)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    ASSERT_EXIT(VerifyInitialEntropyFailure(), ::testing::ExitedWithCode(0), "");
}

TEST(UuidDeathTest, WarmProcessCanInitializeConcurrentThreadsWithoutSystemEntropy)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    ASSERT_EXIT(VerifyWarmConcurrentGenerators(), ::testing::ExitedWithCode(0), "");
}

TEST(UuidDeathTest, WarmForkDerivesAChildSequenceWithoutSystemEntropy)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    ASSERT_EXIT(VerifyForkDerivation(), ::testing::ExitedWithCode(0), "");
}

TEST(UuidTest, GeneratedUuidIsCanonicalVersionFour)
{
    EXPECT_TRUE(IsValidUuid(GenerateUuidV4()));
}

TEST(UuidTest, RejectsNonCanonicalOrNonVersionFourUuid)
{
    EXPECT_TRUE(IsValidUuid("123e4567-e89b-42d3-a456-426614174000"));
    EXPECT_FALSE(IsValidUuid("123e4567-e89b-12d3-a456-426614174000"));
    EXPECT_FALSE(IsValidUuid("123E4567-E89B-42D3-A456-426614174000"));
    EXPECT_FALSE(IsValidUuid("123e4567e89b42d3a456426614174000"));
    EXPECT_FALSE(IsValidUuid(""));
}

}  // namespace
}  // namespace dcp

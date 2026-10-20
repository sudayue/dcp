/**
 * @file Identity/Uuid.cpp
 * @brief UUID 生成与校验实现（stduuid 适配，第三方头不外泄）
 *
 * 进程根种子初始化时取得充分系统熵，线程引擎从完整根种子派生；校验保留严格规范化小写 v4 逻辑
 * （stduuid 的 is_valid_uuid 接受大括号、任意大小写、任意版本与非规范连字符，
 * 不符合 DCP 合同）。
 */

#include "Uuid.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <uuid.h>  // stduuid（第三方，仅本文件出现）

#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "infra/file/UniqueFileDescriptor.h"

namespace dcp {
namespace {
constexpr std::size_t kRootSeedWords = 8;
using RootSeed = std::array<std::uint32_t, kRootSeedWords>;

RootSeed ReadRootSeed()
{
    RootSeed seed{};
    auto* bytes = reinterpret_cast<char*>(seed.data());
    const auto length = seed.size() * sizeof(seed.front());
    std::size_t received = 0;
    while (received < length) {
        const auto count = ::syscall(SYS_getrandom, bytes + received, length - received, 0);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            break;
        }
        received += static_cast<std::size_t>(count);
    }
    if (received == length) {
        return seed;
    }

    // 两个入口均提供系统随机熵；主入口不可用时完整重读设备，绝不以时间或固定值替代根种子。
    file::UniqueFileDescriptor source;
    do {
        source = file::UniqueFileDescriptor(::open("/dev/urandom", O_RDONLY | O_CLOEXEC));
    } while (source.Get() < 0 && errno == EINTR);
    if (source.Get() < 0) {
        throw std::system_error(errno, std::generic_category(), "UUID 根种子的系统随机源均不可用");
    }
    received = 0;
    while (received < length) {
        const auto count = ::read(source.Get(), bytes + received, length - received);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            const auto failure = count == 0 ? EIO : errno;
            throw std::system_error(failure, std::generic_category(), "UUID 根种子的随机设备读取失败");
        }
        received += static_cast<std::size_t>(count);
    }
    return seed;
}

const RootSeed& ProcessRootSeed()
{
    // C++ 保证并发首次初始化及失败后的重试；只支持根种子初始化完成后 fork。
    // DCP 正式启动先生成进程实例身份，工作线程和任务不会再触及系统熵源。
    static const RootSeed seed = ReadRootSeed();
    return seed;
}

class UuidGenerator
{
public:
    std::string Generate()
    {
        const auto processId = ::getpid();
        if (m_processId != processId) {
            Seed(processId);
        }
        std::array<std::uint8_t, 16> bytes{};
        for (std::size_t offset = 0; offset < bytes.size(); offset += 4) {
            const auto word = static_cast<std::uint32_t>(m_engine());
            for (std::size_t index = 0; index < 4; ++index) {
                bytes[offset + index] = static_cast<std::uint8_t>(word >> (index * 8));
            }
        }
        bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0fU) | 0x40U);
        bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3fU) | 0x80U);
        return uuids::to_string(uuids::uuid(bytes));
    }

private:
    void Seed(pid_t processId)
    {
        const auto& root = ProcessRootSeed();
        static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
        static std::atomic<std::uint64_t> sequence{0};
        const auto threadSequence = sequence.fetch_add(1, std::memory_order_relaxed);
        const auto generation = static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
        std::array<std::uint32_t, kRootSeedWords + 5> material{};
        std::copy(root.begin(), root.end(), material.begin());
        material[kRootSeedWords] = static_cast<std::uint32_t>(processId);
        material[kRootSeedWords + 1] = static_cast<std::uint32_t>(threadSequence);
        material[kRootSeedWords + 2] = static_cast<std::uint32_t>(threadSequence >> 32);
        // pid、线程序号和单调时钟仅作域分离；时钟代次避免长期父进程遇到复用 pid 时重播子序列。
        material[kRootSeedWords + 3] = static_cast<std::uint32_t>(generation);
        material[kRootSeedWords + 4] = static_cast<std::uint32_t>(generation >> 32);
        std::seed_seq seed(material.begin(), material.end());
        m_engine.seed(seed);
        m_processId = processId;
    }

    pid_t m_processId = 0;
    std::mt19937 m_engine;
};
}  // namespace

std::string GenerateUuidV4()
{
    thread_local UuidGenerator generator;
    return generator.Generate();
}

bool IsValidUuid(std::string_view value)
{
    if (value.size() != 36) {
        return false;
    }

    for (std::size_t index = 0; index < value.size(); ++index) {
        const bool isSeparator = index == 8 || index == 13 || index == 18 || index == 23;
        if (isSeparator) {
            if (value[index] != '-') {
                return false;
            }
            continue;
        }

        const bool isDigit = value[index] >= '0' && value[index] <= '9';
        const bool isLowercaseHex = value[index] >= 'a' && value[index] <= 'f';
        if (!isDigit && !isLowercaseHex) {
            return false;
        }
    }

    const bool hasVersionFour = value[14] == '4';
    const bool hasRfcVariant = value[19] == '8' || value[19] == '9' || value[19] == 'a' || value[19] == 'b';
    return hasVersionFour && hasRfcVariant;
}

}  // namespace dcp

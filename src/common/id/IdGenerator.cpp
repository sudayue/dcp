/**
 * @file IdGenerator.cpp
 * @brief ID 生成器实现
 */

#include "id/IdGenerator.h"

#include <chrono>
#include <cstdint>
#include <random>
#include <sstream>
#include <thread>

namespace dcp {
namespace {

/// 62 进制字符集：数字 + 大写字母 + 小写字母
const char kAlphaNumericAlphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

/**
 * @brief 获取线程本地随机数生成器
 * @return 线程本地的 Mersenne Twister 随机引擎引用
 * 
 * 为每个线程维护独立随机引擎，避免锁竞争。
 * 种子混入 random_device、时间戳与线程 ID，降低跨进程/跨线程重复概率。
 */
std::mt19937_64& ThreadLocalRng() {
    thread_local std::mt19937_64 rng = []() {
        std::random_device rd;
        const uint64_t nowNs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count());
        const std::size_t threadHash = std::hash<std::thread::id>()(std::this_thread::get_id());
        std::seed_seq seed{
            rd(),
            rd(),
            rd(),
            static_cast<unsigned int>(nowNs & 0xFFFFFFFFULL),
            static_cast<unsigned int>((nowNs >> 32U) & 0xFFFFFFFFULL),
            static_cast<unsigned int>(threadHash & 0xFFFFFFFFULL),
            static_cast<unsigned int>((threadHash >> 32U) & 0xFFFFFFFFULL)};
        return std::mt19937_64(seed);
    }();
    return rng;
}

}  // namespace

/**
 * @brief 生成随机字母数字字符串
 * @param length 目标长度
 * @return 随机字符串
 */
std::string GenerateRandomAlphaNumericId(std::size_t length) {
    std::uniform_int_distribution<std::size_t> dist(0, sizeof(kAlphaNumericAlphabet) - 2);
    std::string id;
    id.reserve(length);

    std::mt19937_64& rng = ThreadLocalRng();
    for (std::size_t index = 0; index < length; ++index) {
        id.push_back(kAlphaNumericAlphabet[dist(rng)]);
    }
    return id;
}

/**
 * @brief 生成请求 ID
 * @param source 请求来源
 * @return 格式化的请求 ID
 */
std::string GenerateRequestId(const std::string& source) {
    const uint64_t nowMs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());

    std::ostringstream stream;
    stream << "req-" << source << "-" << std::hex << nowMs << "-" << GenerateRandomAlphaNumericId(8);
    return stream.str();
}

}  // namespace dcp

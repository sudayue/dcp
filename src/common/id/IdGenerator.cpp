/**
 * @file IdGenerator.cpp
 * @brief ID 生成器实现
 *
 * 提供两种 ID 生成策略：
 * - 随机字母数字 ID：用于 jobId、taskId 等业务主键
 * - 请求链路 ID：用于请求追踪和日志关联
 *
 * @section id_generator_thread_safety 线程安全
 *
 * 本实现使用 butil::fast_rand_less_than 生成随机数，该函数基于线程局部状态，
 * 无需额外同步机制，天然支持多线程并发调用。
 *
 * @section id_generator_charset 字符集说明
 *
 * 随机 ID 使用 62 进制字符集：
 * - 数字：0-9（10 个字符）
 * - 大写字母：A-Z（26 个字符）
 * - 小写字母：a-z（26 个字符）
 *
 * 对于 16 字符长度的 ID，理论组合数为 62^16 ≈ 4.7×10^28，
 * 在实际业务场景中碰撞概率可忽略不计。
 */

#include "id/IdGenerator.h"

#include <chrono>
#include <cstdint>
#include <sstream>

#include <butil/fast_rand.h>

namespace dcp {

namespace {

/**
 * @brief 62 进制字符集
 *
 * 包含数字、大写字母、小写字母，共 62 个字符。
 * 用于生成 URL 安全、易读的随机 ID。
 */
const char kAlphaNumericAlphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

/**
 * @brief 字符集大小
 */
constexpr std::size_t kAlphabetSize = sizeof(kAlphaNumericAlphabet) - 1;

}  // namespace

/**
 * @brief 生成指定长度的随机字母数字字符串
 *
 * 使用 butil::fast_rand_less_than 高性能随机数生成器，
 * 从 62 进制字符集中均匀选取字符组成 ID。
 *
 * @param length 目标字符串长度
 * @return 由数字、大写字母、小写字母组成的随机字符串
 *
 * @note 线程安全：butil::fast_rand_less_than 使用线程局部状态
 * @note 碰撞概率：16 字符 ID 的理论组合数约 4.7×10^28
 */
std::string GenerateRandomAlphaNumericId(std::size_t length) {
    std::string id;
    id.reserve(length);  // 预分配内存，避免多次重分配
    for (std::size_t i = 0; i < length; ++i) {
        // 从 62 进制字符集中随机选取一个字符
        id.push_back(kAlphaNumericAlphabet[butil::fast_rand_less_than(kAlphabetSize)]);
    }
    return id;
}

/**
 * @brief 生成请求链路 ID
 *
 * 格式：req-&lt;source&gt;-&lt;time_hex&gt;-&lt;random8&gt;
 *
 * 组成部分：
 * - "req"：固定前缀，标识请求 ID
 * - source：请求来源标识（如 "http-submit"、"worker-poll"）
 * - time_hex：当前时间戳（毫秒）的十六进制表示
 * - random8：8 字符随机字符串
 *
 * 示例：req-http-submit-18f5a3c200-AbC123dE
 *
 * @param source 请求来源标识
 * @return 格式化的请求链路 ID
 *
 * @note 时间戳便于按时间排序和问题定位
 * @note 随机部分确保多进程/多节点场景不易碰撞
 */
std::string GenerateRequestId(const std::string& source) {
    // 获取当前时间戳（毫秒级）
    const uint64_t nowMs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());

    // 拼接请求 ID：req-<source>-<time_hex>-<random8>
    std::ostringstream stream;
    stream << "req-" << source << "-" << std::hex << nowMs << "-" << GenerateRandomAlphaNumericId(8);
    return stream.str();
}

}  // namespace dcp

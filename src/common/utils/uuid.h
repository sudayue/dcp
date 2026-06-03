/**
 * @file utils/uuid.h
 * @brief UUID v4 生成器
 *
 * 提供符合 RFC 4122 的 UUID v4（随机 UUID）生成函数。
 * 使用 thread_local 随机引擎，线程安全且无锁竞争。
 */

#ifndef DCP_COMMON_UTILS_UUID_H
#define DCP_COMMON_UTILS_UUID_H

#include <string>
#include <array>
#include <random>
#include <chrono>
#include <cstdint>
#include <algorithm>
#include <functional>

namespace dcp {

/**
 * @brief 生成符合 RFC 4122 的 UUID v4（随机 UUID）
 *
 * 格式：xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx
 * 其中 x 为十六进制数字，y 为 8、9、a 或 b
 *
 * @return 36 字符的 UUID 字符串（含 4 个连字符）
 *
 * @note 线程安全：每个线程拥有独立的随机数引擎
 */
inline std::string generate_uuid_v4() {
    thread_local std::mt19937 engine([]() {
        std::random_device rd;
        std::array<uint32_t, 4> seed_data;
        std::generate(seed_data.begin(), seed_data.end(), std::ref(rd));
        std::seed_seq seed(seed_data.begin(), seed_data.end());
        return std::mt19937(seed);
    }());

    std::array<uint8_t, 16> bytes;
    uint32_t rnd;
    size_t idx = 0;
    while (idx < 16) {
        rnd = engine();
        bytes[idx++] = (rnd >> 0) & 0xFF;
        if (idx < 16) bytes[idx++] = (rnd >> 8) & 0xFF;
        if (idx < 16) bytes[idx++] = (rnd >> 16) & 0xFF;
        if (idx < 16) bytes[idx++] = (rnd >> 24) & 0xFF;
    }

    bytes[6] = (bytes[6] & 0x0F) | 0x40;  // 版本 4
    bytes[8] = (bytes[8] & 0x3F) | 0x80;  // RFC 4122 变体

    static constexpr char hex[] = "0123456789abcdef";
    std::string uuid;
    uuid.reserve(36);
    for (int i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) {
            uuid += '-';
        }
        uuid += hex[(bytes[i] >> 4) & 0x0F];
        uuid += hex[bytes[i] & 0x0F];
    }
    return uuid;
}

} // namespace dcp

#endif // DCP_COMMON_UTILS_UUID_H

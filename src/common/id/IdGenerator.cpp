/**
 * @file IdGenerator.cpp
 * @brief ID 生成器实现
 */

#include "id/IdGenerator.h"

#include <chrono>
#include <cstdint>
#include <sstream>

#include <butil/fast_rand.h>

namespace dcp {
namespace {

const char kAlphaNumericAlphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
constexpr std::size_t kAlphabetSize = sizeof(kAlphaNumericAlphabet) - 1;

}  // namespace

std::string GenerateRandomAlphaNumericId(std::size_t length) {
    std::string id;
    id.reserve(length);
    for (std::size_t i = 0; i < length; ++i) {
        id.push_back(kAlphaNumericAlphabet[butil::fast_rand_less_than(kAlphabetSize)]);
    }
    return id;
}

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

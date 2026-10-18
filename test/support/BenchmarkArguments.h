/** @brief 性能探针在分配或登记前共用的正十进制参数边界。 */
#ifndef DCP_TEST_SUPPORT_BENCHMARK_ARGUMENTS_H
#define DCP_TEST_SUPPORT_BENCHMARK_ARGUMENTS_H

#include <charconv>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>

namespace dcp::test {

inline std::size_t ParsePositiveSize(const char* value, const char* name)
{
    const std::string_view input(value);
    std::size_t parsed = 0;
    const auto result = std::from_chars(input.data(), input.data() + input.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != input.data() + input.size() || parsed == 0) {
        throw std::invalid_argument(std::string(name) + " 必须为完整的正十进制整数，且不能超过 size_t 上限");
    }
    return parsed;
}

}  // namespace dcp::test

#endif  // DCP_TEST_SUPPORT_BENCHMARK_ARGUMENTS_H

/**
 * @file TestHelpers.h
 * @brief 跨模块测试通用轮询工具
 */

#ifndef DCP_TEST_SUPPORT_TEST_HELPERS_H
#define DCP_TEST_SUPPORT_TEST_HELPERS_H

#include <chrono>
#include <thread>

namespace dcp {
namespace test {

/**
 * @brief 轮询条件直到满足或超时
 * @param predicate 待检查条件
 * @param timeoutMs 最大等待毫秒数
 * @param intervalMs 轮询间隔毫秒数
 * @return 条件是否在超时前满足
 */
template <typename TPredicate>
bool PollUntil(TPredicate predicate, int timeoutMs = 5000, int intervalMs = 10)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(intervalMs));
    }
    return predicate();
}

}  // namespace test
}  // namespace dcp

#endif  // DCP_TEST_SUPPORT_TEST_HELPERS_H

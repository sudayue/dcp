/**
 * @file compat/MemoryCompat.h
 * @brief C++11 兼容层 — std::make_unique 实现
 *
 * std::make_unique 是 C++14 引入的工具函数，C++11 标准库未提供。
 * 此头文件为 C++11 编译提供等效实现。
 *
 * 注意：定义在 dcp 命名空间中，项目代码使用 dcp::make_unique<T>(...)。
 */

#ifndef DCP_COMMON_COMPAT_MEMORY_COMPAT_H
#define DCP_COMMON_COMPAT_MEMORY_COMPAT_H

#include <memory>
#include <utility>

namespace dcp {

// C++11 兼容：实现 dcp::make_unique（C++14 标准库函数）
// 不定义在 namespace std 中以避免与标准库内部实现冲突。
// 注意：不提供 make_unique<T[]>（数组版本），项目当前仅使用单个对象版本。

template<typename T, typename... Args>
typename std::enable_if<!std::is_array<T>::value, std::unique_ptr<T>>::type
make_unique(Args&&... args) {
    return std::unique_ptr<T>(new T(std::forward<Args>(args)...));
}

}  // namespace dcp

#endif  // DCP_COMMON_COMPAT_MEMORY_COMPAT_H

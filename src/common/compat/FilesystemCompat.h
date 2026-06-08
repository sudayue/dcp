/**
 * @file compat/FilesystemCompat.h
 * @brief C++11 兼容层 — std::experimental::filesystem 别名
 *
 * C++17 起 std::filesystem 为标准库正式组件；本项目使用 C++11，
 * 通过此头文件将 dcp::fs 映射到 std::experimental::filesystem，
 * 使所有模块统一使用 fs:: 前缀，降低未来升回 C++17 的迁移成本。
 */

#ifndef DCP_COMMON_COMPAT_FILESYSTEM_COMPAT_H
#define DCP_COMMON_COMPAT_FILESYSTEM_COMPAT_H

#include <experimental/filesystem>

// 同步引入 C++14 std::make_unique polyfill，减少各文件的兼容性 include
#include "compat/MemoryCompat.h"

namespace dcp {
namespace fs = std::experimental::filesystem;
}  // namespace dcp

#endif  // DCP_COMMON_COMPAT_FILESYSTEM_COMPAT_H

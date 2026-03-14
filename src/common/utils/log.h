/**
 * @file utils/log.h
 * @brief printf 风格日志宏封装
 *
 * 基于 butil LOG 的 printf 风格封装，兼容 Windows (MSVC) 与 GCC/Clang。
 * 使用 __VA_ARGS__ 与 ## 扩展，确保零参数调用时格式正确。
 */

#ifndef DCP_COMMON_UTILS_LOG_H
#define DCP_COMMON_UTILS_LOG_H

#include <butil/logging.h>
#include <butil/string_printf.h>

namespace dcp {

#define DBGLOG(format, ...) do {                                        \
    std::string _dcp_log = butil::string_printf(format, ## __VA_ARGS__); \
    DLOG(INFO) << _dcp_log;                                            \
} while (0)

#define INFOLOG(format, ...) do {                                       \
    std::string _dcp_log = butil::string_printf(format, ## __VA_ARGS__); \
    LOG(INFO) << _dcp_log;                                              \
} while (0)

#define WARNLOG(format, ...) do {                                       \
    std::string _dcp_log = butil::string_printf(format, ## __VA_ARGS__); \
    LOG(WARNING) << _dcp_log;                                           \
} while (0)

#define ERRLOG(format, ...) do {                                        \
    std::string _dcp_log = butil::string_printf(format, ## __VA_ARGS__); \
    LOG(ERROR) << _dcp_log;                                             \
} while (0)

}  // namespace dcp

#endif  // DCP_COMMON_UTILS_LOG_H

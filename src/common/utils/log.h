/**
 * @file utils/log.h
 * @brief printf 风格日志宏 — 基于 butil LOG + string_printf
 *
 * C++11 兼容：__VA_ARGS__ 至少包含格式字符串，直接传参无需 ## 扩展。
 * 调用风格不变（printf 格式），零调用点迁移成本。
 */

#ifndef DCP_COMMON_UTILS_LOG_H
#define DCP_COMMON_UTILS_LOG_H

#include <butil/logging.h>
#include <butil/string_printf.h>

namespace dcp {

// __VA_ARGS__ 在 C++11 中要求至少一个参数，日志调用始终带格式字符串，天然满足。
// do-while(0) 包裹确保 if/else 场景下宏展开为单条语句。
#define DBGLOG(...)  do { DLOG(INFO) << butil::string_printf(__VA_ARGS__); } while (0)
#define INFOLOG(...) do { LOG(INFO) << butil::string_printf(__VA_ARGS__); } while (0)
#define WARNLOG(...) do { LOG(WARNING) << butil::string_printf(__VA_ARGS__); } while (0)
#define ERRLOG(...)  do { LOG(ERROR) << butil::string_printf(__VA_ARGS__); } while (0)

}  // namespace dcp

#endif  // DCP_COMMON_UTILS_LOG_H

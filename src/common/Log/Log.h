/**
 * @file log/Log.h
 * @brief 统一日志宏 — 基于 spdlog（框架与插件共用）
 *
 * printf 风格（INFOLOG/ERRLOG/WARNLOG/DBGLOG），零调用点迁移。
 * fmt::sprintf（spdlog 自带 fmt 的 printf API）处理 % 格式，动态长度、无截断。
 * spdlog 以 shared 方式链接，宿主与插件 .so 共享同一默认 logger。
 *
 * 本头仅含宏，依赖轻（spdlog + fmt），供所有打日志的 TU 包含。
 * 若需设置日志等级/输出文件/轮转等配置项，包含 log/LogConfig.h 调用 dcp::log::Init()。
 *
 * 日志属基础工具，归 dcp_common；插件经 src/ include 路径直接使用本头
 * （插件→common，依赖方向正确，无需 plugin SDK 提供）。
 */
#ifndef DCP_COMMON_LOG_LOG_H
#define DCP_COMMON_LOG_LOG_H

#include <spdlog/spdlog.h>
#include <fmt/printf.h>

// printf 风格日志宏：fmt::sprintf 处理 % 格式，spdlog 输出。
// do-while(0) 包裹确保 if/else 场景下宏展开为单条语句。
#define INFOLOG(...) do { spdlog::info("{}", fmt::sprintf(__VA_ARGS__)); } while (0)
#define WARNLOG(...) do { spdlog::warn("{}", fmt::sprintf(__VA_ARGS__)); } while (0)
#define ERRLOG(...)  do { spdlog::error("{}", fmt::sprintf(__VA_ARGS__)); } while (0)

// DBGLOG：release 构建编译期消除（与历史 butil DLOG 行为一致）
#ifdef NDEBUG
#define DBGLOG(...) do { } while (0)
#else
#define DBGLOG(...) do { spdlog::debug("{}", fmt::sprintf(__VA_ARGS__)); } while (0)
#endif

#endif  // DCP_COMMON_LOG_LOG_H

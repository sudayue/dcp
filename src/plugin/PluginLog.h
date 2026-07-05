/**
 * @file PluginLog.h
 * @brief 统一日志宏 — 基于 spdlog，框架与插件共用
 *
 * printf 风格（INFOLOG/ERRLOG/WARNLOG/DBGLOG），与历史调用点零迁移成本。
 * 用 fmt::sprintf（spdlog 自带 fmt 的 printf 风格 API，动态长度、无截断）把 % 格式
 * 串转为字符串，再交 spdlog 输出。
 *
 * 框架（utils/log.h）与插件 SDK 共用此头，统一到 spdlog，消除 butil LOG 与
 * loader_log.h 双轨日志。spdlog 以 shared 方式链接，宿主与插件 .so 共享同一
 * 默认 logger。
 */

#ifndef DCP_PLUGIN_PLUGIN_LOG_H
#define DCP_PLUGIN_PLUGIN_LOG_H

#include <spdlog/spdlog.h>
#include <fmt/printf.h>

// printf 风格日志宏：fmt::sprintf 处理 % 格式（动态长度），spdlog 输出。
// do-while(0) 包裹确保 if/else 场景下宏展开为单条语句。
#define INFOLOG(...) do { spdlog::info("{}", fmt::sprintf(__VA_ARGS__)); } while (0)
#define WARNLOG(...) do { spdlog::warn("{}", fmt::sprintf(__VA_ARGS__)); } while (0)
#define ERRLOG(...)  do { spdlog::error("{}", fmt::sprintf(__VA_ARGS__)); } while (0)

// DBGLOG：release 构建编译期消除（与历史 butil DLOG / loader_log 行为一致）
#ifdef NDEBUG
#define DBGLOG(...) do { } while (0)
#else
#define DBGLOG(...) do { spdlog::debug("{}", fmt::sprintf(__VA_ARGS__)); } while (0)
#endif

#endif  // DCP_PLUGIN_PLUGIN_LOG_H

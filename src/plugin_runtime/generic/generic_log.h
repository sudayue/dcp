/**
 * @file generic_log.h
 * @brief 轻量日志宏 — 基于 fprintf(stderr) + snprintf，零外部依赖
 *
 * 接口与 utils/log.h 完全兼容（DBGLOG / INFOLOG / WARNLOG / ERRLOG，printf 风格），
 * 供 dcp_generic_plugin 使用，消除对 butil LOG / butil::string_printf（即 libbrpc.so）的链接依赖。
 *
 * 输出格式：<时间戳> <级别> <内容>
 * 示例：2026-06-25 10:00:00 [INF] [GenericDylibPlugin] Initialize: pluginId=...
 */

#ifndef DCP_PLUGIN_RUNTIME_GENERIC_GENERIC_LOG_H
#define DCP_PLUGIN_RUNTIME_GENERIC_GENERIC_LOG_H

#include <cstdarg>
#include <cstdio>
#include <ctime>

namespace dcp {
namespace generic_log {

/** 格式化时间戳到缓冲区，返回写入字节数 */
inline int makeTimestamp(char* buf, int bufSize) {
    time_t now = time(nullptr);
    struct tm tmBuf;
    localtime_r(&now, &tmBuf);
    return strftime(buf, static_cast<size_t>(bufSize), "%Y-%m-%d %H:%M:%S", &tmBuf);
}

/** 输出一行日志到 stderr（带时间戳和级别） */
inline void logLine(const char* level, const char* fmt, ...)
    __attribute__((format(printf, 2, 3)));

inline void logLine(const char* level, const char* fmt, ...) {
    char tsBuf[32];
    makeTimestamp(tsBuf, sizeof(tsBuf));

    // 格式化用户消息到栈缓冲区，避免堆分配
    char msgBuf[4096];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msgBuf, sizeof(msgBuf), fmt, args);
    va_end(args);

    fprintf(stderr, "%s [%s] %s\n", tsBuf, level, msgBuf);
    fflush(stderr);
}

}  // namespace generic_log
}  // namespace dcp

// 日志宏 — 接口与 utils/log.h 完全兼容，printf 风格
#define INFOLOG(...) do { ::dcp::generic_log::logLine("INF", __VA_ARGS__); } while (0)
#define WARNLOG(...) do { ::dcp::generic_log::logLine("WARN", __VA_ARGS__); } while (0)
#define ERRLOG(...)  do { ::dcp::generic_log::logLine("ERR", __VA_ARGS__); } while (0)

// DBGLOG：仅在未定义 NDEBUG 时有效（release 构建中 NDEBUG 通常由 CMake 定义）
#ifdef NDEBUG
#define DBGLOG(...) do { } while (0)
#else
#define DBGLOG(...) do { ::dcp::generic_log::logLine("DBG", __VA_ARGS__); } while (0)
#endif

#endif  // DCP_PLUGIN_RUNTIME_GENERIC_GENERIC_LOG_H

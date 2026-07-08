/**
 * @file LoaderLog.h
 * @brief libdcp_model_loader.so 内部轻量日志宏（零框架依赖）
 *
 * 直接写 stderr，避免引入 dcp_common / spdlog 链接依赖。
 * 格式：[$LEVEL][$TAG] message
 */

#ifndef DCP_PLUGINS_LOADER_LOADER_LOG_H
#define DCP_PLUGINS_LOADER_LOADER_LOG_H

#include <cstdio>
#include <ctime>
#include <stdarg.h>

namespace dcp {

namespace loader_log {

inline void WriteLog(const char* level, const char* tag, const char* fmt, ...)
    __attribute__((format(printf, 3, 4)));

inline void WriteLog(const char* level, const char* tag, const char* fmt, ...)
{
    std::time_t now = std::time(nullptr);
    struct tm tm_buf;
    localtime_r(&now, &tm_buf);
    char timeStr[32];
    std::strftime(timeStr, sizeof(timeStr), "%Y-%m-%d %H:%M:%S", &tm_buf);

    std::fprintf(stderr, "[%s][%s][%s] ", timeStr, level, tag);

    va_list args;
    va_start(args, fmt);
    std::vfprintf(stderr, fmt, args);
    va_end(args);

    std::fprintf(stderr, "\n");
    std::fflush(stderr);
}

}  // namespace loader_log
}  // namespace dcp

#define LOADER_INFOLOG(fmt, ...) dcp::loader_log::WriteLog("INFO", "Loader", fmt, ##__VA_ARGS__)
#define LOADER_WARNLOG(fmt, ...) dcp::loader_log::WriteLog("WARN", "Loader", fmt, ##__VA_ARGS__)
#define LOADER_ERRLOG(fmt, ...)  dcp::loader_log::WriteLog("ERROR", "Loader", fmt, ##__VA_ARGS__)

#endif  // DCP_PLUGINS_LOADER_LOADER_LOG_H

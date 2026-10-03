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
 * 日志属基础工具，归 dcp_log；仓库内插件可直接依赖本头。
 * 插件到 common 的依赖方向保持单向。
 */
#ifndef DCP_COMMON_LOG_LOG_H
#define DCP_COMMON_LOG_LOG_H

#include <fmt/printf.h>
#include <spdlog/spdlog.h>

/// 编译期取路径末尾文件名（去除目录前缀，仅保留 basename）
constexpr const char* SourceBasename(const char* path)
{
    const char* last = path;
    for (const char* p = path; *p; ++p) {
        if (*p == '/' || *p == '\\')
            last = p + 1;
    }
    return last;
}

// printf 风格日志宏：fmt::sprintf 处理 % 格式，spdlog 输出。
// do-while(0) 包裹确保 if/else 场景下宏展开为单条语句。
// 使用 spdlog::source_loc 传入裁剪后的文件名、行号、函数名，由 pattern 渲染。
#define INFOLOG(...)                                                                                         \
    do {                                                                                                     \
        spdlog::log(                                                                                         \
            spdlog::source_loc{SourceBasename(__FILE__), __LINE__, __FUNCTION__}, spdlog::level::info, "{}", \
            fmt::sprintf(__VA_ARGS__)                                                                        \
        );                                                                                                   \
    } while (0)
#define WARNLOG(...)                                                                                         \
    do {                                                                                                     \
        spdlog::log(                                                                                         \
            spdlog::source_loc{SourceBasename(__FILE__), __LINE__, __FUNCTION__}, spdlog::level::warn, "{}", \
            fmt::sprintf(__VA_ARGS__)                                                                        \
        );                                                                                                   \
    } while (0)
#define ERRLOG(...)                                                                                         \
    do {                                                                                                    \
        spdlog::log(                                                                                        \
            spdlog::source_loc{SourceBasename(__FILE__), __LINE__, __FUNCTION__}, spdlog::level::err, "{}", \
            fmt::sprintf(__VA_ARGS__)                                                                       \
        );                                                                                                  \
    } while (0)

// DBGLOG：release 构建编译期消除（与历史 butil DLOG 行为一致）
#ifdef NDEBUG
#define DBGLOG(...) \
    do {            \
    } while (0)
#else
#define DBGLOG(...)                                                                                           \
    do {                                                                                                      \
        spdlog::log(                                                                                          \
            spdlog::source_loc{SourceBasename(__FILE__), __LINE__, __FUNCTION__}, spdlog::level::debug, "{}", \
            fmt::sprintf(__VA_ARGS__)                                                                         \
        );                                                                                                    \
    } while (0)
#endif

#endif  // DCP_COMMON_LOG_LOG_H

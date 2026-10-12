/** @brief printf 日志宏；屏蔽且未启用 backtrace 时不求值参数。 */
#ifndef DCP_INFRA_LOG_LOG_H
#define DCP_INFRA_LOG_LOG_H

#include <fmt/printf.h>
#include <spdlog/spdlog.h>

// 同一 logger 完成等级判断和写入，参数不得承载业务副作用。
#define DCP_LOG_AT_LEVEL(level, ...)                                                                         \
    do {                                                                                                     \
        const auto dcpLogger = spdlog::default_logger();                                                     \
        if (dcpLogger && (dcpLogger->should_log(level) || dcpLogger->should_backtrace())) {                  \
            dcpLogger->log(                                                                                  \
                spdlog::source_loc{__FILE__, __LINE__, __FUNCTION__}, level, "{}", fmt::sprintf(__VA_ARGS__) \
            );                                                                                               \
        }                                                                                                    \
    } while (0)

#define INFOLOG(...) DCP_LOG_AT_LEVEL(spdlog::level::info, __VA_ARGS__)
#define WARNLOG(...) DCP_LOG_AT_LEVEL(spdlog::level::warn, __VA_ARGS__)
#define ERRLOG(...) DCP_LOG_AT_LEVEL(spdlog::level::err, __VA_ARGS__)

// Release 保留编译期消除。
#ifdef NDEBUG
#define DBGLOG(...) \
    do {            \
    } while (0)
#else
#define DBGLOG(...) DCP_LOG_AT_LEVEL(spdlog::level::debug, __VA_ARGS__)
#endif

#endif  // DCP_INFRA_LOG_LOG_H

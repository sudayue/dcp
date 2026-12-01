#include "PluginLog.h"

#include <spdlog/spdlog.h>

namespace dcp::plugin {
namespace {
spdlog::level::level_enum BackendLevel(PluginLogLevel level)
{
    switch (level) {
        case PluginLogLevel::kInfo:
            return spdlog::level::info;
        case PluginLogLevel::kWarning:
            return spdlog::level::warn;
        case PluginLogLevel::kError:
            return spdlog::level::err;
    }
    return spdlog::level::off;
}
}  // namespace

bool IsPluginLogEnabled(PluginLogLevel level)
{
    const auto logger = spdlog::default_logger();
    return logger && (logger->should_log(BackendLevel(level)) || logger->should_backtrace());
}

void WritePluginLog(PluginLogLevel level, std::string_view message, std::source_location source)
{
    if (const auto logger = spdlog::default_logger()) {
        const spdlog::source_loc location{source.file_name(), static_cast<int>(source.line()), source.function_name()};
        logger->log(location, BackendLevel(level), spdlog::string_view_t(message.data(), message.size()));
    }
}
}  // namespace dcp::plugin

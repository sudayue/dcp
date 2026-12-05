/**
 * @file LogConfig.cpp
 * @brief 日志初始化实现 — 终端 + 滚动文件 sink
 *
 * 重依赖（spdlog sinks / filesystem）封闭于此，LogConfig.h 仅暴露配置与接口。
 * 文件 sink 用 spdlog 内置 rotating_file_sink_mt：open/write/flush/rotate 全由
 * spdlog 处理，归档为明文 filename.1/.2…（不压缩）。
 */

#include "LogConfig.h"

#include <cctype>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <vector>

#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include "infra/config/YamlReader.h"

namespace dcp::log {

namespace {

/// 等级字符串 → spdlog level；仅在加载和初始化边界验证，大小写不敏感。
spdlog::level::level_enum ParseLevel(const std::string& levelStr)
{
    std::string upperStr;
    upperStr.reserve(levelStr.size());
    for (char ch : levelStr) {
        upperStr.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
    }
    if (upperStr == "DEBUG") {
        return spdlog::level::debug;
    }
    if (upperStr == "INFO") {
        return spdlog::level::info;
    }
    if (upperStr == "WARN" || upperStr == "WARNING") {
        return spdlog::level::warn;
    }
    if (upperStr == "ERROR") {
        return spdlog::level::err;
    }
    throw std::runtime_error("logging.level 必须为 DEBUG、INFO、WARN、WARNING 或 ERROR: " + levelStr);
}

}  // namespace

namespace {
void Apply(const LogConfig& config, const std::string& filePath, bool periodicFlush)
{
    const spdlog::level::level_enum logLevel = ParseLevel(config.level);

    std::vector<spdlog::sink_ptr> sinks;
    if (config.console) {
        sinks.push_back(std::make_shared<spdlog::sinks::stdout_color_sink_mt>());
    }
    if (!filePath.empty()) {
        sinks.push_back(
            std::make_shared<spdlog::sinks::rotating_file_sink_mt>(filePath, config.maxSize, config.maxFiles)
        );
    }

    if (sinks.empty()) {
        // console=false 且 filePath 空：无 sink，保留 spdlog 默认 stdout logger 仅设等级
        spdlog::set_level(logLevel);
        return;
    }

    auto logger = std::make_shared<spdlog::logger>("dcp", sinks.begin(), sinks.end());
    logger->set_level(logLevel);
    logger->flush_on(spdlog::level::err);
    // 格式：时间 级别 PID-TID 文件:行号 函数名 消息
    logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] [%P-%t] [%s:%# %!] %v");
    spdlog::set_default_logger(logger);
    if (periodicFlush) {
        spdlog::flush_every(std::chrono::seconds(3));
    }
}

}  // namespace

void InitStartup(const LogConfig& config)
{
    Apply(config, {}, false);
}

void Init(const LogConfig& config, const std::string& filePath)
{
    static std::once_flag onceFlag;
    std::call_once(onceFlag, [&] { Apply(config, filePath, true); });
}

void Shutdown()
{
    spdlog::shutdown();
}

LogConfig LoadLogConfig(const YamlReader& reader)
{
    LogConfig config;
    reader.Fill("logging.level", config.level);
    static_cast<void>(ParseLevel(config.level));
    reader.Fill("logging.console", config.console);
    return config;
}

}  // namespace dcp::log

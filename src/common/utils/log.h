/**
 * @file utils/log.h
 * @brief 日志宏入口 — 转发到插件 SDK 的 spdlog 封装（plugin/PluginLog.h）
 *
 * 框架与插件统一使用 spdlog（经由 plugin/PluginLog.h 的 printf 风格宏）。
 * 本头保留 utils/log.h 路径，框架代码无需改动调用点。
 */

#ifndef DCP_COMMON_UTILS_LOG_H
#define DCP_COMMON_UTILS_LOG_H

#include "plugin/PluginLog.h"

#endif  // DCP_COMMON_UTILS_LOG_H

/**
 * @file StandaloneConfig.h
 * @brief Standalone 进程 YAML 配置 Adapter
 */

#ifndef DCP_STANDALONE_STANDALONE_CONFIG_H
#define DCP_STANDALONE_STANDALONE_CONFIG_H

#include <filesystem>

#include "Log/LogConfig.h"
#include "StandaloneApp.h"

namespace dcp {

struct StandaloneProcessConfig
{
    StandaloneApp::Options appOptions;
    log::LogConfig logging;
};

/** @brief 从 YAML 构建类型化 Standalone 配置 */
StandaloneProcessConfig LoadStandaloneProcessConfig(const std::filesystem::path& path);

}  // namespace dcp

#endif  // DCP_STANDALONE_STANDALONE_CONFIG_H

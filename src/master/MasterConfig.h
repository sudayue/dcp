/**
 * @file MasterConfig.h
 * @brief Master 进程 YAML 配置 Adapter
 */

#ifndef DCP_MASTER_MASTER_CONFIG_H
#define DCP_MASTER_MASTER_CONFIG_H

#include <filesystem>

#include "Log/LogConfig.h"
#include "MasterApp.h"

namespace dcp {

struct MasterProcessConfig
{
    MasterAppOptions appOptions;
    log::LogConfig logging;
};

/** @brief 从 YAML 构建类型化 Master 配置 */
MasterProcessConfig LoadMasterProcessConfig(const std::filesystem::path& path);

}  // namespace dcp

#endif  // DCP_MASTER_MASTER_CONFIG_H

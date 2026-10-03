/**
 * @file MasterConfig.h
 * @brief Master 进程 YAML 配置适配器
 *
 * 从 YAML 文件加载 Master 进程级配置（应用选项 + 日志配置），
 * 由 main() 一次性构建后分别传入 MasterApp 和日志初始化。
 */

#ifndef DCP_MASTER_APP_MASTER_CONFIG_H
#define DCP_MASTER_APP_MASTER_CONFIG_H

#include <filesystem>

#include "App/MasterApp.h"
#include "Log/LogConfig.h"

namespace dcp {

/**
 * @brief Master 进程级配置（应用选项 + 日志配置）
 *
 * 由 main() 经 LoadMasterProcessConfig 从 YAML 一次性构建，appOptions 传入 MasterApp，
 * logging 传入日志初始化。
 */
struct MasterProcessConfig
{
    MasterAppOptions appOptions;
    log::LogConfig logging;
};

/**
 * @brief 从 YAML 构建类型化 Master 配置
 * @param path YAML 配置文件路径
 * @return Master 进程配置
 * @throws std::runtime_error 配置值超出允许范围时抛出
 */
MasterProcessConfig LoadMasterProcessConfig(const std::filesystem::path& path);

}  // namespace dcp

#endif  // DCP_MASTER_APP_MASTER_CONFIG_H

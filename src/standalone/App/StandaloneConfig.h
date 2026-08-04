/**
 * @file StandaloneConfig.h
 * @brief Standalone 进程 YAML 配置适配器
 *
 * 从 YAML 文件加载 Standalone 进程级配置（Master/Worker localhost 组合选项与日志配置），
 * 由 main() 一次性构建后分别传入 StandaloneApp 和日志初始化。
 */

#ifndef DCP_STANDALONE_APP_STANDALONE_CONFIG_H
#define DCP_STANDALONE_APP_STANDALONE_CONFIG_H

#include <filesystem>

#include "Log/LogConfig.h"
#include "App/StandaloneApp.h"

namespace dcp {

/**
 * @brief Standalone 进程级配置（应用选项 + 日志配置）
 *
 * 由 main() 经 LoadStandaloneProcessConfig 从 YAML 一次性构建，appOptions 传入 StandaloneApp，
 * logging 传入日志初始化。
 */
struct StandaloneProcessConfig
{
    StandaloneApp::Options appOptions;
    log::LogConfig logging;
};

/**
 * @brief 校验 Standalone 正式 Master/Worker 组合参数
 * @throws std::runtime_error 端口、endpoint 或运行参数无效
 */
void ValidateStandaloneOptions(const StandaloneApp::Options& options);

/**
 * @brief 从 YAML 构建类型化 Standalone 配置
 * @param path YAML 配置文件路径
 * @return Standalone 进程配置
 * @throws std::runtime_error 配置值无效时抛出
 */
StandaloneProcessConfig LoadStandaloneProcessConfig(const std::filesystem::path& path);

}  // namespace dcp

#endif  // DCP_STANDALONE_APP_STANDALONE_CONFIG_H

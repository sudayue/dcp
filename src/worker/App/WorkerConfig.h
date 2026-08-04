/**
 * @file WorkerConfig.h
 * @brief Worker 进程 YAML 配置适配器
 *
 * 从 YAML 文件加载 Worker 进程级配置（固定 Master/Worker endpoint、应用选项与日志配置），
 * 由 main() 一次性构建后分别传入 WorkerApp 和日志初始化。
 */

#ifndef DCP_WORKER_APP_WORKER_CONFIG_H
#define DCP_WORKER_APP_WORKER_CONFIG_H

#include <filesystem>

#include "Log/LogConfig.h"
#include "App/WorkerApp.h"

namespace dcp {

/**
 * @brief Worker 进程级配置（应用选项 + 日志配置）
 *
 * 由 main() 经 LoadWorkerProcessConfig 从 YAML 一次性构建，appOptions 传入 WorkerApp，
 * logging 传入日志初始化。
 */
struct WorkerProcessConfig
{
    WorkerApp::Options appOptions;
    log::LogConfig logging;
};

/**
 * @brief 从 YAML 构建类型化 Worker 配置
 * @param path YAML 配置文件路径
 * @return Worker 进程配置
 * @throws std::runtime_error 配置值无效时抛出
 */
WorkerProcessConfig LoadWorkerProcessConfig(const std::filesystem::path& path);

}  // namespace dcp

#endif  // DCP_WORKER_APP_WORKER_CONFIG_H

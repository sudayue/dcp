/**
 * @file WorkerConfig.h
 * @brief Worker 进程 YAML 配置 Adapter
 */

#ifndef DCP_WORKER_WORKER_CONFIG_H
#define DCP_WORKER_WORKER_CONFIG_H

#include <filesystem>

#include "Log/LogConfig.h"
#include "WorkerApp.h"

namespace dcp {

struct WorkerProcessConfig
{
    WorkerApp::Options appOptions;
    log::LogConfig logging;
};

/** @brief 从 YAML 构建类型化 Worker 配置 */
WorkerProcessConfig LoadWorkerProcessConfig(const std::filesystem::path& path);

}  // namespace dcp

#endif  // DCP_WORKER_WORKER_CONFIG_H

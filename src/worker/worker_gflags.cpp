/**
 * @file worker_gflags.cpp
 * @brief Worker 进程 gflags 定义
 *
 * 将 Worker 相关配置定义为 gflags，便于 WorkerApp 及单测直接读取，
 * 无需通过 Options 层层传递。
 */

#include <gflags/gflags.h>

DEFINE_int32(max_concurrency, 4, "Max concurrent tasks");

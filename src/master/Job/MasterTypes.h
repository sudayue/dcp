/**
 * @file MasterTypes.h
 * @brief Master 模块共享类型定义
 *
 * 作业管理模块使用的运行模式定义。
 */

#ifndef DCP_MASTER_JOB_MASTER_TYPES_H
#define DCP_MASTER_JOB_MASTER_TYPES_H

namespace dcp {

/// Master 运行模式
enum class RunMode
{
    kStandalone,  ///< 单机模式（进程内执行，无 Worker RPC）
    kDistributed  ///< 分布式模式（通过 brpc 调度 Worker 执行）
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_MASTER_TYPES_H

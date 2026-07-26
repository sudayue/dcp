/**
 * @file WorkerSessionInvalidator.h
 * @brief 编排 Worker 会话目录失效与绑定 Job 收敛
 */

#ifndef DCP_MASTER_WORKER_WORKER_SESSION_INVALIDATOR_H
#define DCP_MASTER_WORKER_WORKER_SESSION_INVALIDATOR_H

#include <cstddef>
#include <string>

#include "WorkerExecutionPort.h"

namespace dcp {

class JobRegistry;
class WorkerDirectory;

/** @brief 在不耦合目录与 Job 模块的前提下统一处理 Worker 会话失效 */
class WorkerSessionInvalidator
{
public:
    /**
     * @brief 构造失效编排器；两个依赖必须比本对象长寿
     * @param directory Worker Session 目录
     * @param registry Job 投影注册表
     */
    WorkerSessionInvalidator(WorkerDirectory& directory, JobRegistry& registry);

    /**
     * @brief compare-and-remove 会话，并结束仅绑定该旧会话的非终态 Job
     * @param target 预期失效的精确 Worker Session
     * @param errorMessage 写入关联非终态 Job 的失败原因
     * @return 目录中精确匹配的 Session 被删除时返回 true
     */
    bool Invalidate(const WorkerDispatchTarget& target, const std::string& errorMessage);

    /**
     * @brief 批量移除过期会话，并在一次注册表扫描中收敛关联 Job
     * @return 本次实际移除的过期 Session 数量
     */
    std::size_t ExpireSessions();

private:
    WorkerDirectory& m_directory;
    JobRegistry& m_registry;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_SESSION_INVALIDATOR_H

/**
 * @file JobDispatcher.h
 * @brief 作业分发器
 *
 * 作业分发逻辑，负责：
 * - 异步作业分发（bthread 管理）
 * - 统一执行路径（通过 ExecutionPort 接口）
 * - 执行结果持久化（直接写入 JobRuntime）
 */

#ifndef DCP_MASTER_JOB_JOB_DISPATCHER_H
#define DCP_MASTER_JOB_JOB_DISPATCHER_H

#include <atomic>
#include <memory>
#include <string>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "Application/Execution/ExecutionPort.h"
#include "JobRuntime.h"

namespace dcp {

/**
 * @brief 作业分发器
 *
 * 管理异步作业分发的 bthread 生命周期。
 * 由 JobManager 持有，隐藏 bthread 生命周期与完成回调。
 */
class JobDispatcher
{
public:
    JobDispatcher(JobRuntime* jobRuntime, std::shared_ptr<ExecutionPort> executionPort);
    ~JobDispatcher();

    JobDispatcher(const JobDispatcher&) = delete;
    JobDispatcher& operator=(const JobDispatcher&) = delete;

    /**
     * @brief 异步分发作业
     *
     * 创建 bthread 执行 JobRoutine。bthread 内部使用 unique_ptr 接管 ctx 所有权。
     */
    void DispatchAsync(const std::string& jobId, const std::string& payloadJson, const std::string& pluginId);

private:
    struct DispatchCtx
    {
        std::string jobId;
        std::string payloadJson;
        std::string pluginId;
        JobDispatcher* self;
    };

    static void* JobRoutine(void* arg);
    void MarkJobFinished();

    std::shared_ptr<ExecutionPort> m_executionPort;
    JobRuntime* m_jobRuntime;
    std::atomic<int> m_runningBthreads{0};
    bthread::Mutex m_doneMutex;
    bthread::ConditionVariable m_allDoneCv;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_DISPATCHER_H

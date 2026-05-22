/**
 * @file service/JobDispatcher.h
 * @brief 作业分发器
 *
 * 从 MasterServiceImpl 中提取的作业分发逻辑，负责：
 * - 异步作业分发（bthread 管理）
 * - 统一执行路径（通过 JobExecutor 抽象）
 * - 执行结果持久化（委托 ResultPersister）
 */

#ifndef DCP_MASTER_JOB_DISPATCHER_H
#define DCP_MASTER_JOB_DISPATCHER_H

#include <atomic>
#include <memory>
#include <string>

#include "executor/JobExecutor.h"
#include "runtime/JobRuntime.h"

namespace dcp {

/**
 * @brief 作业分发器
 *
 * 管理异步作业分发的 bthread 生命周期。
 * 由 MasterServiceImpl 持有，替代原本内联的 JobRoutine / DispatchJobAsync。
 */
class JobDispatcher {
public:
    explicit JobDispatcher(JobRuntime* jobRuntime);
    ~JobDispatcher();

    JobDispatcher(const JobDispatcher&) = delete;
    JobDispatcher& operator=(const JobDispatcher&) = delete;

    void SetExecutor(std::unique_ptr<JobExecutor> executor);
    JobExecutor* GetExecutor() const { return m_executor.get(); }

    void SetOutputDir(const std::string& outputDir) { m_outputDir = outputDir; }

    /**
     * @brief 异步分发作业
     *
     * 创建 bthread 执行 JobRoutine。bthread 内部使用 unique_ptr 接管 ctx 所有权。
     */
    void DispatchAsync(const std::string& jobId, const std::string& algorithm,
                       const std::string& payloadJson);

    /**
     * @brief 当前运行中的 bthread 数量
     */
    int RunningBthreadCount() const { return m_runningBthreads.load(); }

private:
    struct DispatchCtx {
        std::string jobId;
        std::string payloadJson;
        std::string algorithm;
        std::string outputDir;
        JobDispatcher* self;
    };

    static void* JobRoutine(void* arg);

    std::unique_ptr<JobExecutor> m_executor;
    JobRuntime* m_jobRuntime;
    std::string m_outputDir;
    std::atomic<int> m_runningBthreads{0};
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_DISPATCHER_H

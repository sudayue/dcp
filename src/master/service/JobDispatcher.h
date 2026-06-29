/**
 * @file service/JobDispatcher.h
 * @brief 作业分发器
 *
 * 从 MasterServiceImpl 中提取的作业分发逻辑，负责：
 * - 异步作业分发（bthread 管理）
 * - 统一执行路径（通过 JobExecutor 抽象）
 * - 执行结果持久化（直接写入 JobRuntime）
 */

#ifndef DCP_MASTER_JOB_DISPATCHER_H
#define DCP_MASTER_JOB_DISPATCHER_H

#include <atomic>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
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

    /// 设置作业执行器（Local 或 RPC）
    ///
    /// 采用 shared_ptr 共享所有权：执行器可被多个持有方共享（如 standalone 模式下
    /// WorkerComponent 同时被 StandaloneApp 与 JobDispatcher 持有），引用计数保证
    /// 在飞 bthread 访问期间执行器对象存活，避免析构顺序导致的悬垂指针。
    void SetExecutor(std::shared_ptr<JobExecutor> executor);

    /// 获取当前执行器（供测试用）
    ///
    /// 返回非拥有裸指针，调用方不得跨 bthread yield 点持有；所有权由 m_executor 管理。
    JobExecutor* GetExecutor() const { return m_executor.get(); }

    /**
     * @brief 异步分发作业
     *
     * 创建 bthread 执行 JobRoutine。bthread 内部使用 unique_ptr 接管 ctx 所有权。
     */
    void DispatchAsync(const std::string& jobId, const std::string& algorithm,
                       const std::string& payloadJson,
                       int id = -1, const std::string& pluginId = "");

private:
    struct DispatchCtx {
        std::string jobId;
        std::string payloadJson;
        std::string algorithm;
        int id = -1;
        std::string pluginId;
        JobDispatcher* self;
    };

    static void* JobRoutine(void* arg);

    std::shared_ptr<JobExecutor> m_executor;
    JobRuntime* m_jobRuntime;
    std::atomic<int> m_runningBthreads{0};
    bthread::Mutex m_doneMutex;
    bthread::ConditionVariable m_allDoneCv;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_DISPATCHER_H

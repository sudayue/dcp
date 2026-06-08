/**
 * @file service/JobDispatcher.cpp
 * @brief 作业分发器实现
 */

#include "JobDispatcher.h"

#include <memory>

#include "compat/MemoryCompat.h"

#include <bthread/bthread.h>
#include <butil/time.h>

#include "Metrics.h"
#include "plugin_runtime.pb.h"
#include "utils/log.h"

namespace dcp {

JobDispatcher::JobDispatcher(JobRuntime* jobRuntime)
    : m_jobRuntime(jobRuntime) {}

JobDispatcher::~JobDispatcher() {
    // 等待所有进行中的 bthread 结束（条件变量替代忙等轮询）
    const int64_t maxWaitMs = 240000;
    std::unique_lock<bthread::Mutex> lock(m_doneMutex);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(maxWaitMs);
    while (m_runningBthreads.load() != 0) {
        auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) {
            WARNLOG("JobDispatcher destructor timed out after %ld ms, %d bthread(s) still running",
                    static_cast<long>(maxWaitMs), m_runningBthreads.load());
            break;
        }
        m_allDoneCv.wait_for(lock, remaining * 1000);
    }
}

void JobDispatcher::SetExecutor(std::unique_ptr<JobExecutor> executor) {
    m_executor = std::move(executor);
}

void JobDispatcher::DispatchAsync(const std::string& jobId,
                                   const std::string& algorithm,
                                   const std::string& payloadJson,
                                   int id,
                                   const std::string& pluginId) {
    auto ctx = dcp::make_unique<DispatchCtx>();
    ctx->jobId = jobId;
    ctx->payloadJson = payloadJson;
    ctx->algorithm = algorithm;
    ctx->id = id;
    ctx->pluginId = pluginId;
    ctx->self = this;

    bthread_t tid;
    m_runningBthreads.fetch_add(1);
    if (bthread_start_background(&tid, nullptr, &JobDispatcher::JobRoutine,
                                  static_cast<void*>(ctx.get())) != 0) {
        m_runningBthreads.fetch_sub(1);
        dcp::plugin::v1::AlgorithmResult emptyResult;
        m_jobRuntime->CompleteJob(jobId, emptyResult,
                                   "failed to start dispatch bthread", false);
        return;
    }
    ctx.release();
}

void* JobDispatcher::JobRoutine(void* arg) {
    std::unique_ptr<DispatchCtx> ctx(static_cast<DispatchCtx*>(arg));
    if (!ctx || !ctx->self) {
        ERRLOG("JobRoutine: null context or self pointer");
        return nullptr;
    }

    int64_t startTimeMs = butil::gettimeofday_ms();
    auto* self = ctx->self;

    // 构造 PluginExecuteRequest
    dcp::plugin::v1::PluginExecuteRequest execRequest;
    execRequest.set_request_id(ctx->jobId);
    execRequest.set_algorithm(ctx->algorithm);
    execRequest.set_payload_json(ctx->payloadJson);
    execRequest.set_id(ctx->id);
    execRequest.set_plugin_id(ctx->pluginId);

    dcp::plugin::v1::PluginExecuteResponse execResponse;

    if (!self->m_executor) {
        ERRLOG("JobRoutine: executor not initialized for job=%s", ctx->jobId.c_str());
        dcp::plugin::v1::AlgorithmResult emptyResult;
        self->m_jobRuntime->CompleteJob(ctx->jobId, emptyResult,
                                         "executor not initialized", false);
        self->m_runningBthreads.fetch_sub(1);
        self->m_allDoneCv.notify_one();
        return nullptr;
    }

    bool ok = self->m_executor->Execute(&execRequest, &execResponse);
    bool isBusinessSuccess = ok && execResponse.code() == 0;
    std::string errorMsg = execResponse.message();

    if (ok && isBusinessSuccess) {
        self->m_jobRuntime->CompleteJob(ctx->jobId,
                                         execResponse.result(), "ok", true);
    } else if (!ok) {
        dcp::plugin::v1::AlgorithmResult emptyResult;
        self->m_jobRuntime->CompleteJob(ctx->jobId, emptyResult, errorMsg, false);
    } else {
        // ok=true 但 code!=0：业务层失败
        dcp::plugin::v1::AlgorithmResult emptyResult;
        self->m_jobRuntime->CompleteJob(ctx->jobId, emptyResult, errorMsg, false);
    }

    // 记录指标
    int64_t elapsedMs = butil::gettimeofday_ms() - startTimeMs;
    metrics::jobLatency << elapsedMs;
    metrics::RecordJobCompleted(ctx->algorithm, isBusinessSuccess, elapsedMs);
    if (isBusinessSuccess) {
        metrics::jobSucceeded << 1;
    } else {
        metrics::jobFailed << 1;
        if (!ok) {
            metrics::dispatchRpcFailed << 1;
        }
    }
    metrics::jobRunningCount.set_value(
        static_cast<int64_t>(self->m_jobRuntime->GetJobCount()) -
        static_cast<int64_t>(self->m_jobRuntime->GetCompletedJobCount()));

    self->m_runningBthreads.fetch_sub(1);
    self->m_allDoneCv.notify_one();
    return nullptr;
}

}  // namespace dcp

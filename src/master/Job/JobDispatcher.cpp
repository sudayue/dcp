/**
 * @file JobDispatcher.cpp
 * @brief 作业分发器实现
 */

#include "JobDispatcher.h"

#include <memory>
#include <mutex>

#include <bthread/bthread.h>

#include "plugin_runtime.pb.h"
#include "Log/Log.h"

namespace dcp {

JobDispatcher::JobDispatcher(JobRuntime* jobRuntime) : m_jobRuntime(jobRuntime) {}

JobDispatcher::~JobDispatcher()
{
    // 后台任务持有 this，析构前必须等待全部任务退出，不能超时后继续销毁对象。
    std::unique_lock<bthread::Mutex> lock(m_doneMutex);
    while (m_runningBthreads.load() != 0) {
        m_allDoneCv.wait(lock);
    }
}

void JobDispatcher::SetExecutor(std::shared_ptr<JobExecutor> executor)
{
    m_executor = std::move(executor);
}

void JobDispatcher::DispatchAsync(const std::string& jobId, const std::string& payloadJson, int id,
                                  const std::string& pluginId)
{
    auto ctx = std::make_unique<DispatchCtx>();
    ctx->jobId = jobId;
    ctx->payloadJson = payloadJson;
    ctx->id = id;
    ctx->pluginId = pluginId;
    ctx->self = this;

    bthread_t tid;
    {
        std::lock_guard<bthread::Mutex> lock(m_doneMutex);
        m_runningBthreads.fetch_add(1);
    }
    if (bthread_start_background(&tid, nullptr, &JobDispatcher::JobRoutine, static_cast<void*>(ctx.get())) != 0) {
        MarkJobFinished();
        dcp::plugin::v1::AlgorithmResult emptyResult;
        m_jobRuntime->CompleteJob(jobId, emptyResult, "无法启动作业分发 bthread", false);
        return;
    }
    ctx.release();
}

void* JobDispatcher::JobRoutine(void* arg)
{
    std::unique_ptr<DispatchCtx> ctx(static_cast<DispatchCtx*>(arg));
    if (!ctx || !ctx->self) {
        ERRLOG("作业分发上下文或分发器指针为空");
        return nullptr;
    }

    auto* self = ctx->self;

    // 构造 PluginExecuteRequest（algorithm 留空，由 PluginHost 取 manifest 首个算法兜底；
    // 路由以 plugin_id / id 为准，Master 不再做算法级 Worker 选择）
    dcp::plugin::v1::PluginExecuteRequest execRequest;
    execRequest.set_request_id(ctx->jobId);
    execRequest.set_payload_json(ctx->payloadJson);
    if (!ctx->pluginId.empty()) {
        execRequest.set_plugin_id(ctx->pluginId);
    } else if (ctx->id >= 0) {
        execRequest.set_id(ctx->id);
    }

    dcp::plugin::v1::PluginExecuteResponse execResponse;

    if (!self->m_executor) {
        ERRLOG("作业执行器尚未初始化：job=%s", ctx->jobId.c_str());
        dcp::plugin::v1::AlgorithmResult emptyResult;
        self->m_jobRuntime->CompleteJob(ctx->jobId, emptyResult, "作业执行器尚未初始化", false);
        self->MarkJobFinished();
        return nullptr;
    }

    bool ok = self->m_executor->Execute(&execRequest, &execResponse);
    bool isBusinessSuccess = ok && execResponse.code() == 0;
    std::string errorMsg = execResponse.message();

    if (ok && isBusinessSuccess) {
        self->m_jobRuntime->CompleteJob(ctx->jobId, execResponse.result(), "ok", true);
    } else if (!ok) {
        dcp::plugin::v1::AlgorithmResult emptyResult;
        self->m_jobRuntime->CompleteJob(ctx->jobId, emptyResult, errorMsg, false);
    } else {
        // ok=true 但 code!=0：业务层失败
        dcp::plugin::v1::AlgorithmResult emptyResult;
        self->m_jobRuntime->CompleteJob(ctx->jobId, emptyResult, errorMsg, false);
    }

    self->MarkJobFinished();
    return nullptr;
}

void JobDispatcher::MarkJobFinished()
{
    std::lock_guard<bthread::Mutex> lock(m_doneMutex);
    m_runningBthreads.fetch_sub(1);
    m_allDoneCv.notify_all();
}

}  // namespace dcp

/**
 * @file RemoteJobExecutor.cpp
 * @brief RPC 作业执行器实现
 *
 * 通过 brpc 调用远程 WorkerService::ExecuteJob 执行作业，
 * 将 ExecuteJobResponse 转换为统一的 PluginExecuteResponse。
 */

#include "RemoteJobExecutor.h"

#include <brpc/controller.h>
#include <bthread/bthread.h>

#include "Log/Log.h"
#include "Observability/PluginMetrics.h"
#include "plugins/PluginConstants.h"
#include "scheduler.pb.h"

namespace dcp {

RemoteJobExecutor::RemoteJobExecutor(TargetedChannelProvider targetProvider, PluginInfoProvider pluginInfoProvider,
                                     int maxRetries)
    : m_targetProvider(std::move(targetProvider)),
      m_pluginInfoProvider(std::move(pluginInfoProvider)),
      m_maxRetries(maxRetries)
{
}

bool RemoteJobExecutor::Execute(const dcp::plugin::v1::PluginExecuteRequest* pluginReq,
                                dcp::plugin::v1::PluginExecuteResponse* pluginResp)
{
    if (!pluginReq || !pluginResp) {
        ERRLOG("作业执行请求或响应指针为空");
        return false;
    }

    // 先验证并转换业务请求，避免基础设施错误掩盖协议参数错误。
    dcp::v1::ExecuteJobRequest rpcReq;
    rpcReq.set_job_id(pluginReq->request_id());
    rpcReq.set_algorithm(pluginReq->algorithm());
    rpcReq.set_payload_json(pluginReq->payload_json());
    switch (pluginReq->route_target_case()) {
        case dcp::plugin::v1::PluginExecuteRequest::kPluginId:
            rpcReq.set_plugin_id(pluginReq->plugin_id());
            break;
        case dcp::plugin::v1::PluginExecuteRequest::kId:
            rpcReq.set_id(pluginReq->id());
            break;
        case dcp::plugin::v1::PluginExecuteRequest::ROUTE_TARGET_NOT_SET:
            pluginResp->set_code(kPluginErrorMissingParam);
            pluginResp->set_message("缺少插件路由目标");
            return false;
    }

    if (!m_targetProvider) {
        pluginResp->set_code(kPluginErrorTransportError);
        pluginResp->set_message("Worker 路由提供器尚未初始化");
        return false;
    }

    INFOLOG("正在分发作业：job=%s plugin_id=%s algorithm=%s", pluginReq->request_id().c_str(),
            pluginReq->plugin_id().c_str(), pluginReq->algorithm().c_str());

    // 带重试的 RPC 调用
    std::vector<std::string> excludedEndpoints;
    for (int attempt = 0; attempt <= m_maxRetries; ++attempt) {
        const auto target = m_targetProvider(pluginReq->plugin_id(), excludedEndpoints);
        if (!target.has_value() || target->channel == nullptr) {
            PluginMetrics::Instance().RecordRouteUnavailable();
            pluginResp->set_code(kPluginErrorTransportError);
            pluginResp->set_message("没有持有目标插件的可用 Worker");
            return false;
        }
        if (!target->endpoint.empty()) {
            excludedEndpoints.push_back(target->endpoint);
        }

        dcp::v1::WorkerService_Stub stub(target->channel);
        dcp::v1::ExecuteJobResponse rpcResp;
        brpc::Controller cntl;

        stub.ExecuteJob(&cntl, &rpcReq, &rpcResp, nullptr);

        // RPC 传输失败，尝试重试
        if (cntl.Failed()) {
            PluginMetrics::Instance().RecordTransportError();
            if (attempt < m_maxRetries) {
                PluginMetrics::Instance().RecordDispatchRetry();
                WARNLOG("RPC 调用失败，准备重试：attempt=%d/%d job=%s plugin_id=%s error=%s", attempt + 1,
                        m_maxRetries + 1, pluginReq->request_id().c_str(), pluginReq->plugin_id().c_str(),
                        cntl.ErrorText().c_str());
                bthread_usleep(1000 * 1000);  // 1s backoff
                continue;
            }
            // 重试耗尽
            pluginResp->set_code(kPluginErrorTransportError);
            pluginResp->set_message(cntl.ErrorText());
            WARNLOG("RPC 调用在 %d 次尝试后仍失败：job=%s plugin_id=%s error=%s", m_maxRetries + 1,
                    pluginReq->request_id().c_str(), pluginReq->plugin_id().c_str(), cntl.ErrorText().c_str());
            return false;
        }

        // Worker 端业务失败（不重试，业务错误无法通过重试修复）
        bool hasResult = rpcResp.has_result();
        if (rpcResp.code() != 0 || !hasResult) {
            if (rpcResp.code() == kPluginErrorUnknownAlgorithm && attempt < m_maxRetries && !target->endpoint.empty()) {
                PluginMetrics::Instance().RecordRouteMismatch();
                PluginMetrics::Instance().RecordDispatchRetry();
                WARNLOG("Worker 快照失配，换节点重试: job=%s plugin_id=%s endpoint=%s", pluginReq->request_id().c_str(),
                        pluginReq->plugin_id().c_str(), target->endpoint.c_str());
                continue;
            }
            // 业务失败或无结果
            WARNLOG("Worker 返回业务错误：job=%s plugin_id=%s code=%d message=%s", pluginReq->request_id().c_str(),
                    pluginReq->plugin_id().c_str(), rpcResp.code(), rpcResp.message().c_str());
            pluginResp->set_code(rpcResp.code());
            pluginResp->set_message(rpcResp.message());
            return true;
        }

        // 执行成功，透传 AlgorithmResult 到 PluginExecuteResponse
        pluginResp->set_code(rpcResp.code());
        pluginResp->set_message(rpcResp.message());
        pluginResp->mutable_result()->CopyFrom(rpcResp.result());

        return true;
    }

    // 不应到达此处，但作为安全保障
    pluginResp->set_code(kPluginErrorTransportError);
    pluginResp->set_message("RPC 重试循环意外结束");
    return false;
}

std::vector<dcp::v1::PluginInfo> RemoteJobExecutor::GetPluginsInfo() const
{
    if (m_pluginInfoProvider) {
        return m_pluginInfoProvider();
    }
    return {};
}

}  // namespace dcp

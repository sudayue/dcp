/**
 * @file RpcJobExecutor.cpp
 * @brief RPC 作业执行器实现
 *
 * 通过 brpc 调用远程 WorkerService::ExecuteJob 执行作业，
 * 将 ExecuteJobResponse 转换为统一的 PluginExecuteResponse。
 */

#include "RpcJobExecutor.h"

#include <brpc/controller.h>
#include <bthread/bthread.h>

#include "scheduler.pb.h"
#include "plugins/PluginConstants.h"
#include "Log/Log.h"

namespace dcp {

namespace {
// GetPluginsInfo 查询 RPC 超时（ms）。元数据查询非热路径，给足 3s。
constexpr int kGetPluginsInfoRpcTimeoutMs = 3000;
}  // namespace

RpcJobExecutor::RpcJobExecutor(ChannelProvider channelProvider, int maxRetries)
    : m_channelProvider(std::move(channelProvider)), m_maxRetries(maxRetries) {}

bool RpcJobExecutor::Execute(const dcp::plugin::v1::PluginExecuteRequest* pluginReq,
                             dcp::plugin::v1::PluginExecuteResponse* pluginResp)
{
    if (!pluginReq || !pluginResp) {
        ERRLOG("null request or response pointer");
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

    if (!m_channelProvider) {
        pluginResp->set_code(kPluginErrorTransportError);
        pluginResp->set_message("channel provider not initialized");
        return false;
    }

    brpc::Channel* channel = m_channelProvider();
    if (channel == nullptr) {
        pluginResp->set_code(kPluginErrorTransportError);
        pluginResp->set_message("no available worker channel");
        return false;
    }

    INFOLOG("dispatching: job=%s plugin_id=%s algorithm=%s", pluginReq->request_id().c_str(),
            pluginReq->plugin_id().c_str(), pluginReq->algorithm().c_str());

    dcp::v1::WorkerService_Stub stub(channel);

    // 带重试的 RPC 调用
    for (int attempt = 0; attempt <= m_maxRetries; ++attempt) {
        dcp::v1::ExecuteJobResponse rpcResp;
        brpc::Controller cntl;

        stub.ExecuteJob(&cntl, &rpcReq, &rpcResp, nullptr);

        // RPC 传输失败，尝试重试
        if (cntl.Failed()) {
            if (attempt < m_maxRetries) {
                WARNLOG("RPC failed (attempt %d/%d): job=%s, plugin_id=%s, error=%s, retrying...",
                        attempt + 1, m_maxRetries + 1, pluginReq->request_id().c_str(),
                        pluginReq->plugin_id().c_str(), cntl.ErrorText().c_str());
                bthread_usleep(1000 * 1000);  // 1s backoff
                continue;
            }
            // 重试耗尽
            pluginResp->set_code(kPluginErrorTransportError);
            pluginResp->set_message(cntl.ErrorText());
            WARNLOG("RPC failed after %d attempts: job=%s, plugin_id=%s, error=%s", m_maxRetries + 1,
                pluginReq->request_id().c_str(), pluginReq->plugin_id().c_str(), cntl.ErrorText().c_str());
            return false;
        }

        // Worker 端业务失败（不重试，业务错误无法通过重试修复）
        bool hasResult = rpcResp.has_result();
        if (rpcResp.code() != 0 || !hasResult) {
            // 业务失败或无结果
            WARNLOG("worker returned business error: job=%s, plugin_id=%s, code=%d, msg=%s",
                    pluginReq->request_id().c_str(), pluginReq->plugin_id().c_str(),
                    rpcResp.code(), rpcResp.message().c_str());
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
    pluginResp->set_message("retry loop exhausted unexpectedly");
    return false;
}

std::vector<dcp::v1::PluginInfo> RpcJobExecutor::GetPluginsInfo() const {
    if (!m_channelProvider) {
        WARNLOG("channel provider not initialized");
        return {};
    }

    brpc::Channel* channel = m_channelProvider();
    if (channel == nullptr) {
        WARNLOG("no available worker channel");
        return {};
    }

    // Worker 同构（所有 Worker 支持全量算法），rr 通道取任一 Worker 即得完整插件集
    dcp::v1::WorkerService_Stub stub(channel);
    dcp::v1::GetPluginsInfoRequest req;
    dcp::v1::GetPluginsInfoResponse resp;
    brpc::Controller cntl;
    cntl.set_timeout_ms(kGetPluginsInfoRpcTimeoutMs);

    stub.GetPluginsInfo(&cntl, &req, &resp, nullptr);
    if (cntl.Failed()) {
        WARNLOG("GetPluginsInfo RPC failed: error=%s", cntl.ErrorText().c_str());
        return {};
    }
    if (resp.code() != 0) {
        WARNLOG("GetPluginsInfo business error: code=%d msg=%s", resp.code(), resp.message().c_str());
        return {};
    }

    std::vector<dcp::v1::PluginInfo> result;
    result.reserve(resp.plugins_size());
    for (const auto& plugin : resp.plugins()) {
        result.push_back(plugin);
    }
    return result;
}

}  // namespace dcp

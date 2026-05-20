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

#include <cassert>

#include "scheduler.pb.h"
#include "utils/log.h"

namespace dcp {

RpcJobExecutor::RpcJobExecutor(ChannelProvider channelProvider, int maxRetries)
    : m_channelProvider(std::move(channelProvider)),
      m_maxRetries(maxRetries) {}

bool RpcJobExecutor::Execute(const google::protobuf::Message* request,
                              google::protobuf::Message* response) {
    if (!request || !response) {
        return false;
    }
    auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);
    assert(request->GetDescriptor() == dcp::plugin::v1::PluginExecuteRequest::descriptor());
    assert(response->GetDescriptor() == dcp::plugin::v1::PluginExecuteResponse::descriptor());

    if (!m_channelProvider) {
        pluginResp->set_code(500);
        pluginResp->set_message("channel provider not initialized");
        return false;
    }

    brpc::Channel* channel = m_channelProvider(pluginReq->algorithm());
    if (channel == nullptr) {
        pluginResp->set_code(503);
        pluginResp->set_message("no available worker channel for algorithm: " + pluginReq->algorithm());
        return false;
    }

    // 构造 Worker 线协议请求（薄转换层）
    dcp::v1::ExecuteJobRequest rpcReq;
    rpcReq.set_job_id(pluginReq->request_id());
    rpcReq.set_algorithm(pluginReq->algorithm());
    // 透传 Any payload
    rpcReq.mutable_payload()->CopyFrom(pluginReq->payload());

    dcp::v1::WorkerService_Stub stub(channel);

    // 带重试的 RPC 调用
    for (int attempt = 0; attempt <= m_maxRetries; ++attempt) {
        dcp::v1::ExecuteJobResponse rpcResp;
        brpc::Controller cntl;

        stub.ExecuteJob(&cntl, &rpcReq, &rpcResp, nullptr);

        // RPC 传输失败，尝试重试
        if (cntl.Failed()) {
            if (attempt < m_maxRetries) {
                WARNLOG("RpcJobExecutor RPC failed (attempt %d/%d): job=%s, algorithm=%s, error=%s, retrying...",
                        attempt + 1, m_maxRetries + 1,
                        pluginReq->request_id().c_str(), pluginReq->algorithm().c_str(), cntl.ErrorText().c_str());
                bthread_usleep(1000 * 1000);  // 1s backoff
                continue;
            }
            // 重试耗尽
            pluginResp->set_code(5001);
            pluginResp->set_message(cntl.ErrorText());
            WARNLOG("RpcJobExecutor RPC failed after %d attempts: job=%s, algorithm=%s, error=%s",
                    m_maxRetries + 1, pluginReq->request_id().c_str(), pluginReq->algorithm().c_str(), cntl.ErrorText().c_str());
            return false;
        }

        // Worker 端业务失败（不重试，业务错误无法通过重试修复）
        // 从 ExecuteJobResponse.result (Any) 判断是否有业务结果
        // 如果 Any 为空或不含 AlgorithmResult，视为失败
        dcp::plugin::v1::AlgorithmResult algoResult;
        bool hasResult = rpcResp.result().Is<dcp::plugin::v1::AlgorithmResult>();
        if (hasResult) {
            rpcResp.result().UnpackTo(&algoResult);
        }

        if (rpcResp.code() != 0 || !hasResult) {
            // 业务失败或无结果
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
    pluginResp->set_code(5001);
    pluginResp->set_message("retry loop exhausted unexpectedly");
    return false;
}

bool RpcJobExecutor::HasAlgorithm(const std::string& algorithm) const {
    // 分布式模式下由 Worker 侧负责校验算法可用性
    // Master 无法预知所有 Worker 支持的算法，因此始终返回 true
    (void)algorithm;
    return true;
}

std::vector<std::string> RpcJobExecutor::ListAlgorithms() const {
    // 分布式模式的算法列表由 MasterServiceImpl 从 JobRuntime 获取
    // RpcJobExecutor 本身不维护算法列表
    return {};
}

}  // namespace dcp

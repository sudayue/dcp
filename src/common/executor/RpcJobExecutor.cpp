/**
 * @file RpcJobExecutor.cpp
 * @brief RPC 作业执行器实现
 *
 * 通过 brpc 调用远程 WorkerService::ExecuteJob 执行作业，
 * 将 ExecuteJobResponse 转换为统一的 JobExecutionResult。
 */

#include "RpcJobExecutor.h"

#include <brpc/controller.h>
#include <bthread/bthread.h>

#include "scheduler.pb.h"
#include "utils/log.h"

namespace dcp {

RpcJobExecutor::RpcJobExecutor(ChannelProvider channelProvider, int maxRetries)
    : m_channelProvider(std::move(channelProvider)),
      m_maxRetries(maxRetries) {}

bool RpcJobExecutor::Execute(const std::string& jobId,
                              const std::string& algorithm,
                              const std::string& payloadJson,
                              const std::string& /*outputDir*/,
                              JobExecutionResult* result) {
    if (!m_channelProvider) {
        result->code = 500;
        result->message = "channel provider not initialized";
        result->success = false;
        return false;
    }

    brpc::Channel* channel = m_channelProvider(algorithm);
    if (channel == nullptr) {
        result->code = 503;
        result->message = "no available worker channel for algorithm: " + algorithm;
        result->success = false;
        return false;
    }

    // 构造 RPC 请求
    dcp::v1::ExecuteJobRequest req;
    req.set_job_id(jobId);
    req.set_payload_json(payloadJson);
    req.set_algorithm(algorithm);

    dcp::v1::WorkerService_Stub stub(channel);

    // 带重试的 RPC 调用
    for (int attempt = 0; attempt <= m_maxRetries; ++attempt) {
        dcp::v1::ExecuteJobResponse resp;
        brpc::Controller cntl;

        stub.ExecuteJob(&cntl, &req, &resp, nullptr);

        // RPC 传输失败，尝试重试
        if (cntl.Failed()) {
            if (attempt < m_maxRetries) {
                WARNLOG("RpcJobExecutor RPC failed (attempt %d/%d): job=%s, algorithm=%s, error=%s, retrying...",
                        attempt + 1, m_maxRetries + 1,
                        jobId.c_str(), algorithm.c_str(), cntl.ErrorText().c_str());
                bthread_usleep(1000 * 1000);  // 1s backoff
                continue;
            }
            // 重试耗尽
            result->code = 5001;
            result->message = cntl.ErrorText();
            result->success = false;
            WARNLOG("RpcJobExecutor RPC failed after %d attempts: job=%s, algorithm=%s, error=%s",
                    m_maxRetries + 1, jobId.c_str(), algorithm.c_str(), cntl.ErrorText().c_str());
            return false;
        }

        // Worker 端业务失败（不重试，业务错误无法通过重试修复）
        if (!resp.success()) {
            result->code = resp.code();
            result->message = resp.message();
            result->success = false;
            return true;
        }

        // 执行成功，转换结果
        result->code = resp.code();
        result->message = resp.message();
        result->success = true;

        if (resp.result_data().empty()) {
            result->hasFilename = false;
        } else {
            result->resultData = resp.result_data();
            if (resp.has_result_filename() && !resp.result_filename().empty()) {
                result->resultFilename = resp.result_filename();
                result->hasFilename = true;
            } else {
                result->hasFilename = false;
            }
        }

        return true;
    }

    // 不应到达此处，但作为安全保障
    result->code = 5001;
    result->message = "retry loop exhausted unexpectedly";
    result->success = false;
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

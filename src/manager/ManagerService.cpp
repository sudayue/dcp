/**
 * @file ManagerService.cpp
 * @brief Manager 核心服务实现（protobuf 统一类型）
 *
 * 任务分发通过 bthread 内同步 RPC 调用 Worker，传输可靠性由
 * brpc Channel 的 timeout/max_retry/circuit_breaker/backup_request 保证。
 */

#include "ManagerService.h"

#include <memory>

#include <bthread/bthread.h>
#include <brpc/channel.h>
#include <brpc/controller.h>
#include <butil/logging.h>
#include <nlohmann/json.hpp>

#include "error/ErrorCode.h"
#include "model/JobModel.h"
#include "policy/ShardPolicy.h"

namespace dcp {

bool ManagerService::InitChannel(const std::string& workerFile, const std::string& loadBalancer,
                                 int connectTimeoutMs, int timeoutMs, int maxRetry) {
    m_channel = std::make_unique<brpc::Channel>();
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.connection_type = "pooled";
    options.connect_timeout_ms = connectTimeoutMs;
    options.timeout_ms = timeoutMs;
    options.enable_circuit_breaker = true;
    options.max_retry = maxRetry;
    options.hc_option.health_check_path = "/health";
    options.hc_option.health_check_timeout_ms = 500;

    std::string namingService = "file://" + workerFile;
    if (m_channel->Init(namingService.c_str(), loadBalancer.c_str(), &options) != 0) {
        LOG(ERROR) << "Failed to init dispatch channel: " << namingService;
        return false;
    }
    LOG(INFO) << "Dispatch channel initialized: naming_service=" << namingService
              << ", load_balancer=" << loadBalancer;
    return true;
}

ManagerService::ManagerService(const DispatchChannelOptions* channelOpts)
    : m_jobRuntime(std::make_unique<JobRuntime>()) {
    if (!m_jobRuntime->Init("./config/workers.list")) {
        LOG(ERROR) << "Failed to initialize JobRuntime: ./config/workers.list";
    }

    DispatchChannelOptions opts;
    if (channelOpts != nullptr) {
        opts = *channelOpts;
    }
    if (!InitChannel("./config/workers.list", "rr",
                    opts.connectTimeoutMs, opts.timeoutMs, opts.maxRetry)) {
        LOG(ERROR) << "Failed to initialize dispatch channel";
    }
    LOG(INFO) << "ManagerService started";
}

ManagerService::~ManagerService() {
    while (m_runningBthreads.load() > 0) {
        bthread_usleep(1000);
    }
    LOG(INFO) << "ManagerService stopped";
}

void* ManagerService::TaskRoutine(void* arg) {
    std::unique_ptr<TaskDispatchCtx> ctx(static_cast<TaskDispatchCtx*>(arg));
    if (ctx == nullptr || ctx->self == nullptr) {
        return nullptr;
    }

    brpc::Controller cntl;
    dcp::v1::ExecuteTaskRequest req;
    dcp::v1::ExecuteTaskResponse resp;
    req.set_task_id(ctx->taskId);
    req.set_job_id(ctx->jobId);
    req.set_payload_json(ctx->payloadJson);

    dcp::v1::WorkerService_Stub stub(ctx->channel);
    stub.ExecuteTask(&cntl, &req, &resp, nullptr);

    bool ok = !cntl.Failed() && resp.success();
    ctx->self->m_jobRuntime->CompleteTask(
        ctx->taskId, ok,
        ok ? resp.result_ref() : "",
        ok ? resp.result_message() : cntl.ErrorText());

    ctx->self->m_runningBthreads.fetch_sub(1);
    return nullptr;
}

void ManagerService::SubmitJob(const std::string& inputPayload,
                               const std::string& requestId,
                               dcp::v1::SubmitJobResponse* response) {
    std::string errorMsg;
    if (!ValidateInputPayload(inputPayload, &errorMsg)) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message(errorMsg);
        response->set_status("REJECTED");
        return;
    }

    std::vector<std::string> shardPayloads;
    try {
        auto baseConfig = nlohmann::json::parse(inputPayload);

        std::vector<double> freqs, srcDepths, angles;
        std::vector<std::string> strategyTypes;
        std::vector<std::string> rangeStrs;

        if (baseConfig.contains("freqs") && baseConfig["freqs"].is_array()) {
            for (const auto& v : baseConfig["freqs"]) {
                if (v.is_number()) freqs.push_back(v.get<double>());
            }
            if (!freqs.empty()) {
                strategyTypes.push_back("frequency");
                std::string rangeStr;
                for (size_t i = 0; i < freqs.size(); ++i) {
                    if (i > 0) rangeStr += ",";
                    rangeStr += std::to_string(freqs[i]);
                }
                rangeStrs.push_back(rangeStr);
            }
        }

        if (baseConfig.contains("srcDepths") && baseConfig["srcDepths"].is_array()) {
            for (const auto& v : baseConfig["srcDepths"]) {
                if (v.is_number()) srcDepths.push_back(v.get<double>());
            }
            if (!srcDepths.empty()) {
                strategyTypes.push_back("sourceDepth");
                std::string rangeStr;
                for (size_t i = 0; i < srcDepths.size(); ++i) {
                    if (i > 0) rangeStr += ",";
                    rangeStr += std::to_string(srcDepths[i]);
                }
                rangeStrs.push_back(rangeStr);
            }
        }

        if (baseConfig.contains("angles") && baseConfig["angles"].is_array()) {
            for (const auto& v : baseConfig["angles"]) {
                if (v.is_number()) angles.push_back(v.get<double>());
            }
            if (!angles.empty()) {
                strategyTypes.push_back("angle");
                std::string rangeStr;
                for (size_t i = 0; i < angles.size(); ++i) {
                    if (i > 0) rangeStr += ",";
                    rangeStr += std::to_string(angles[i]);
                }
                rangeStrs.push_back(rangeStr);
            }
        }

        ShardStrategy shardStrategy;
        if (strategyTypes.size() > 1) {
            shardStrategy = ShardStrategyProcessor::ParseStrategies(strategyTypes, rangeStrs, 1);
        } else if (strategyTypes.size() == 1) {
            shardStrategy = ShardStrategyProcessor::ParseStrategy(strategyTypes[0], rangeStrs[0], 1);
        }

        if (!shardStrategy.strategies.empty()) {
            auto shardConfigs = ShardStrategyProcessor::GenerateShards(shardStrategy, baseConfig, 1);
            for (auto& shard : shardConfigs) {
                shardPayloads.push_back(shard.dump());
            }
        }
    } catch (const std::exception&) {
    }

    if (shardPayloads.empty()) {
        shardPayloads.push_back(inputPayload);
    }

    m_jobRuntime->CreateJob(requestId, shardPayloads, response);
    if (response->code() != 0) {
        return;
    }

    dcp::v1::QueryJobResponse queryResp;
    m_jobRuntime->QueryJob(response->job_id(), &queryResp);
    for (const auto& task : queryResp.tasks()) {
        // 先设置任务为 RUNNING 状态
        m_jobRuntime->SetTaskRunning(task.task_id());

        auto* ctx = new TaskDispatchCtx;
        ctx->taskId = task.task_id();
        ctx->jobId = queryResp.job_id();
        ctx->payloadJson = m_jobRuntime->GetTaskPayload(task.task_id());
        ctx->channel = m_channel.get();
        ctx->self = this;

        bthread_t tid;
        m_runningBthreads.fetch_add(1);
        if (bthread_start_background(&tid, nullptr, &ManagerService::TaskRoutine, ctx) != 0) {
            m_runningBthreads.fetch_sub(1);
            delete ctx;
            m_jobRuntime->CompleteTask(task.task_id(), false, "", "failed to start dispatch bthread");
        }
    }
}

void ManagerService::QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response) {
    if (jobId.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("job_id is required");
        return;
    }
    m_jobRuntime->QueryJob(jobId, response);
}

void ManagerService::CancelJob(const std::string& jobId,
                               const std::string& reason,
                               dcp::v1::CancelJobResponse* response) {
    (void)reason;
    if (jobId.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("job_id is required");
        response->set_accepted(false);
        return;
    }
    m_jobRuntime->CancelJob(jobId, response);
}

void ManagerService::RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                                    dcp::v1::RegisterWorkerResponse* response) {
    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }
    m_jobRuntime->RegisterWorker(request, response);
}

void ManagerService::Heartbeat(const dcp::v1::HeartbeatRequest& request,
                               dcp::v1::HeartbeatResponse* response) {
    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }
    m_jobRuntime->Heartbeat(request, response);
}

void ManagerService::UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                      dcp::v1::UnregisterWorkerResponse* response) {
    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }
    m_jobRuntime->UnregisterWorker(request, response);
    LOG(INFO) << "Worker unregistered: endpoint=" << request.endpoint();
}

bool ManagerService::ValidateInputPayload(const std::string& payload, std::string* errorMsg) const {
    if (payload.empty()) {
        *errorMsg = "inputPayload is required";
        return false;
    }
    if (payload.front() != '{' || payload.back() != '}') {
        *errorMsg = "inputPayload must be JSON object string";
        return false;
    }
    return true;
}

}  // namespace dcp

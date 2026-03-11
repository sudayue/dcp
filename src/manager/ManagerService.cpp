/**
 * @file ManagerService.cpp
 * @brief Manager 核心服务实现（protobuf 统一类型）
 */

#include "ManagerService.h"

#include <memory>

#include <bthread/bthread.h>
#include <butil/logging.h>
#include <nlohmann/json.hpp>

#include "dispatcher/TaskDispatcher.h"
#include "error/ErrorCode.h"
#include "model/JobModel.h"
#include "policy/ShardPolicy.h"

namespace dcp {

ManagerService::ManagerService()
    : m_jobRuntime(std::make_unique<JobRuntime>()),
      m_dispatcher(std::make_unique<TaskDispatcher>()) {
    if (!m_jobRuntime->Init("./config/workers.list")) {
        LOG(ERROR) << "Failed to initialize JobRuntime: ./config/workers.list";
    }

    if (!m_dispatcher->Init("./config/workers.list", "rr")) {
        LOG(ERROR) << "Failed to initialize TaskDispatcher";
    }

    LOG(INFO) << "ManagerService started";
}

ManagerService::~ManagerService() {
    // 等待所有 bthread 完成
    while (m_runningBthreads.load() > 0) {
        bthread_usleep(1000);  // 1ms
    }
    LOG(INFO) << "ManagerService stopped";
}

void* ManagerService::TaskRoutine(void* arg) {
    std::unique_ptr<TaskDispatchCtx> ctx(static_cast<TaskDispatchCtx*>(arg));
    if (ctx == nullptr || ctx->self == nullptr) {
        return nullptr;
    }

    // 同步调用，单次投递（状态已在 SubmitJob 中设置为 RUNNING）
    auto result = ctx->self->m_dispatcher->DispatchSync(
        ctx->taskId, ctx->jobId, ctx->payloadJson);

    ctx->self->m_jobRuntime->CompleteTask(
        ctx->taskId, result.success, result.resultRef, result.message);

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

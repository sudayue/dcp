/**
 * @file ManagerService.cpp
 * @brief Manager 核心服务实现（protobuf 统一类型）
 *
 * 实现作业提交、查询、取消，Worker 注册/心跳，任务结果上报等核心编排逻辑。
 * 分片策略在此处理，JobRuntime 仅负责纯存储。
 */

#include "ManagerService.h"

#include <butil/logging.h>

#include "error/ErrorCode.h"
#include "model/JobModel.h"
#include "policy/ShardPolicy.h"
#include <nlohmann/json.hpp>

namespace dcp {

// ==================== 构造/析构 ====================

ManagerService::ManagerService()
    : m_jobRuntime(std::make_unique<JobRuntime>()),
      m_taskDispatcher(std::make_unique<TaskDispatcher>()) {

    if (!m_jobRuntime->Init("./config/workers.list")) {
        LOG(ERROR) << "Failed to initialize JobRuntime: ./config/workers.list";
    }
    if (!m_taskDispatcher->Init("./config/workers.list", "rr")) {
        LOG(ERROR) << "Failed to initialize TaskDispatcher: ./config/workers.list";
    }

    LOG(INFO) << "ManagerService started";
}

ManagerService::~ManagerService() {
    LOG(INFO) << "ManagerService stopped";
}

// ==================== 北向 API ====================

void ManagerService::SubmitJob(
    const std::string& inputPayload,
    const std::string& requestId,
    dcp::v1::SubmitJobResponse* response) {

    std::string errorMsg;
    if (!ValidateInputPayload(inputPayload, &errorMsg)) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message(errorMsg);
        response->set_status("REJECTED");
        return;
    }

    // 分片逻辑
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
        // parse failure: use original payload
    }

    if (shardPayloads.empty()) {
        shardPayloads.push_back(inputPayload);
    }

    // 创建作业和任务
    m_jobRuntime->CreateJob(requestId, shardPayloads, response);

    // 分发任务
    if (response->code() == 0) {
        dcp::v1::QueryJobResponse queryResp;
        m_jobRuntime->QueryJob(response->job_id(), &queryResp);

        for (const auto& task : queryResp.tasks()) {
            std::string payloadJson = m_jobRuntime->GetTaskPayload(task.task_id());
            m_jobRuntime->SetTaskRunning(task.task_id());
            m_taskDispatcher->DispatchAsync(
                task.task_id(),
                queryResp.job_id(),
                "bellhop-tl",
                payloadJson,  // 使用实际的 payload
                0);
        }
    }
}

void ManagerService::QueryJob(
    const std::string& jobId,
    dcp::v1::QueryJobResponse* response) {

    if (jobId.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("job_id is required");
        return;
    }
    m_jobRuntime->QueryJob(jobId, response);
}

void ManagerService::CancelJob(
    const std::string& jobId,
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

// ==================== 南向 API ====================

void ManagerService::RegisterWorker(
    const dcp::v1::RegisterWorkerRequest& request,
    dcp::v1::RegisterWorkerResponse* response) {

    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }
    m_jobRuntime->RegisterWorker(request, response);
}

void ManagerService::Heartbeat(
    const dcp::v1::HeartbeatRequest& request,
    dcp::v1::HeartbeatResponse* response) {

    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }
    m_jobRuntime->Heartbeat(request, response);
}

void ManagerService::UnregisterWorker(
    const dcp::v1::UnregisterWorkerRequest& request,
    dcp::v1::UnregisterWorkerResponse* response) {

    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }
    m_jobRuntime->UnregisterWorker(request, response);
    LOG(INFO) << "Worker unregistered: endpoint=" << request.endpoint();
}

void ManagerService::ReportTaskResult(
    const dcp::v1::ReportResultRequest& request,
    dcp::v1::ReportResultResponse* response) {

    if (request.task_id().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("task_id is required");
        return;
    }
    m_jobRuntime->ReportTaskResult(request, response);
}

// ==================== 私有方法 ====================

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

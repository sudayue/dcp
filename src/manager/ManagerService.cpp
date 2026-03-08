/**
 * @file ManagerService.cpp
 * @brief Manager 核心服务实现（protobuf 统一类型）
 *
 * 实现作业提交、查询、取消，Worker 注册/心跳，任务结果上报等核心编排逻辑。
 * 分片策略在此处理，Store 仅负责纯存储。
 */

#include "ManagerService.h"

#include <cstring>

#include <butil/logging.h>
#include <butil/time.h>

#include "error/ErrorCode.h"
#include "model/JobModel.h"
#include "store/ManagerStore.h"
#include "store/ShardPolicy.h"
#include <nlohmann/json.hpp>

namespace dcp {

// ==================== Initialization ====================

void ManagerService::InitializeStore(const Options& options, const std::function<uint64_t()>& nowMsProvider) {
    (void)options;
    auto actualNowMsProvider = nowMsProvider
        ? nowMsProvider
        : std::function<uint64_t()>([]() { return ManagerService::DefaultNowMs(); });
    m_store = std::make_unique<ManagerStore>(actualNowMsProvider);
    m_workerStore = std::make_unique<WorkerStore>(actualNowMsProvider);
}

ManagerService::ManagerService(
    const Options& options,
    const std::function<uint64_t()>& nowMsProvider)
    : m_heartbeatIntervalSec(options.heartbeatIntervalSec > 0 ? options.heartbeatIntervalSec : 5),
      m_heartbeatTimeoutMs(options.heartbeatTimeoutMs > 0 ? options.heartbeatTimeoutMs : 15000),
      m_leaseTimeoutMs(options.leaseTimeoutMs > 0 ? options.leaseTimeoutMs : 60000),
      m_workerRegistry(std::make_unique<WorkerRegistry>()),
      m_taskDispatcher(std::make_unique<TaskDispatcher>()),
      m_running(true),
      m_cleanupTimerId(0) {

    auto actualNowMsProvider = nowMsProvider
        ? nowMsProvider
        : std::function<uint64_t()>([]() { return ManagerService::DefaultNowMs(); });

    InitializeStore(options, nowMsProvider);

    m_leaseManager.reset(new LeaseManager(
        m_store.get(), m_leaseTimeoutMs, actualNowMsProvider));
    m_leaseManager->Start();

    if (!m_workerRegistry->Init(options.workerRegistryFile)) {
        LOG(ERROR) << "Failed to initialize WorkerRegistry: " << options.workerRegistryFile;
    }
    if (!m_taskDispatcher->Init(options.workerRegistryFile, options.loadBalancer)) {
        LOG(ERROR) << "Failed to initialize TaskDispatcher with file: " << options.workerRegistryFile;
    }

    ScheduleNextCleanup();
    LOG(INFO) << "ManagerService started";
}

ManagerService::ManagerService()
    : ManagerService(Options(), {}) {
}

ManagerService::~ManagerService() {
    m_running.store(false);
    if (m_cleanupTimerId != 0) {
        bthread_timer_del(m_cleanupTimerId);
        m_cleanupTimerId = 0;
    }
    LOG(INFO) << "ManagerService stopped";
}

// ==================== Northbound API ====================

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

    // Phase 4：分片逻辑从 ManagerStore 移至此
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

    // 在存储中创建作业和任务
    m_store->CreateJob(requestId, shardPayloads, response);

    // 向 Worker 分发任务
    if (response->code() == 0) {
        dcp::v1::QueryJobResponse queryResp;
        m_store->QueryJob(response->job_id(), &queryResp);

        for (const auto& task : queryResp.tasks()) {
            m_store->SetTaskRunning(task.task_id());
            m_taskDispatcher->DispatchAsync(
                task.task_id(),
                queryResp.job_id(),
                "bellhop-tl",
                "",  // payload stored in store, not passed here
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
    m_store->QueryJob(jobId, response);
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
    m_store->CancelJob(jobId, response);
}

// ==================== Southbound API ====================

void ManagerService::RegisterWorker(
    const dcp::v1::RegisterWorkerRequest& request,
    dcp::v1::RegisterWorkerResponse* response) {
    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }
    m_workerStore->RegisterWorker(request, response, m_heartbeatIntervalSec);
    if (response->code() == 0 && m_workerRegistry) {
        m_workerRegistry->AddWorker(request.endpoint());
    }
}

void ManagerService::Heartbeat(
    const dcp::v1::HeartbeatRequest& request,
    dcp::v1::HeartbeatResponse* response) {
    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }
    m_workerStore->Heartbeat(request, response, m_heartbeatTimeoutMs);
}

void ManagerService::UnregisterWorker(
    const dcp::v1::UnregisterWorkerRequest& request,
    dcp::v1::UnregisterWorkerResponse* response) {
    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }
    m_workerStore->UnregisterWorker(request, response);
    if (response->code() == 0 && m_workerRegistry) {
        m_workerRegistry->RemoveWorker(request.endpoint());
        LOG(INFO) << "Worker unregistered: endpoint=" << request.endpoint();
    }
}

void ManagerService::ReportTaskResult(
    const dcp::v1::ReportResultRequest& request,
    dcp::v1::ReportResultResponse* response) {
    if (request.task_id().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("task_id is required");
        return;
    }
    m_store->ReportTaskResult(request, response);
}

// ==================== Private ====================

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

uint64_t ManagerService::DefaultNowMs() {
    const auto now = std::chrono::steady_clock::now();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
}

void ManagerService::OnCleanupTimerWrapper(void* arg) {
    auto* self = static_cast<ManagerService*>(arg);
    if (!self->m_running.load()) return;
    self->CleanupOfflineWorkers();
    if (self->m_running.load()) {
        self->ScheduleNextCleanup();
    }
}

void ManagerService::ScheduleNextCleanup() {
    timespec ts = butil::milliseconds_from_now(kWorkerCleanupIntervalMs);
    int rc = bthread_timer_add(&m_cleanupTimerId, ts, &ManagerService::OnCleanupTimerWrapper, this);
    if (rc != 0) {
        LOG(ERROR) << "Failed to schedule worker cleanup timer: " << rc;
    }
}

void ManagerService::CleanupOfflineWorkers() {
    if (!m_store || !m_workerRegistry) return;
    auto offlineEndpoints = m_workerStore->GetOfflineWorkerEndpoints(m_heartbeatTimeoutMs);
    for (const auto& endpoint : offlineEndpoints) {
        LOG(WARNING) << "Removing offline worker: " << endpoint;
        m_workerRegistry->RemoveWorker(endpoint);
        m_workerStore->RemoveWorkerByEndpoint(endpoint);
    }
}

}  // namespace dcp

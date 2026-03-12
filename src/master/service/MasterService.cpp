/**
 * @file service/MasterService.cpp
 * @brief Master 核心服务实现
 *
 * 实现 Master 的核心业务逻辑，包括：
 * - 作业提交与分片策略应用
 * - 任务分发到 Worker
 * - 作业查询与取消
 * - Worker 注册、心跳、注销
 *
 * @section master_service_impl_dispatch 任务分发机制
 *
 * 任务分发采用 bthread 并发模式：
 * - 每个 Task 创建一个独立 bthread 执行 RPC 调用
 * - brpc Channel 内置 timeout/retry/circuit_breaker/backup_request
 * - 使用 file:// 命名服务实现 Worker 负载均衡
 *
 * @see dcp::MasterService
 */

#include "service/MasterService.h"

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

/**
 * @brief 初始化分发 Channel
 *
 * 创建并配置 brpc Channel，连接到 Worker 集群。
 *
 * Channel 配置：
 * - 协议：baidu_std（brpc 默认协议）
 * - 连接类型：pooled（连接池）
 * - 熔断器：启用
 * - 健康检查：/health 路径
 *
 * @param workerFile Worker 列表文件路径
 * @param loadBalancer 负载均衡策略（如 "rr" 表示轮询）
 * @param connectTimeoutMs 连接超时（毫秒）
 * @param timeoutMs RPC 超时（毫秒）
 * @param maxRetry 最大重试次数
 * @return true 成功，false 失败
 */
bool MasterService::InitChannel(const std::string& workerFile, const std::string& loadBalancer,
                                 int connectTimeoutMs, int timeoutMs, int maxRetry) {
    m_channel = std::make_unique<brpc::Channel>();
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";           // brpc 默认协议
    options.connection_type = "pooled";       // 使用连接池
    options.connect_timeout_ms = connectTimeoutMs;
    options.timeout_ms = timeoutMs;
    options.enable_circuit_breaker = true;    // 启用熔断器
    options.max_retry = maxRetry;
    // 健康检查配置
    options.hc_option.health_check_path = "/health";
    options.hc_option.health_check_timeout_ms = 500;

    // 使用 file:// 命名服务，从 workerFile 读取 Worker 列表
    std::string namingService = "file://" + workerFile;
    if (m_channel->Init(namingService.c_str(), loadBalancer.c_str(), &options) != 0) {
        LOG(ERROR) << "Failed to init dispatch channel: " << namingService;
        return false;
    }
    LOG(INFO) << "Dispatch channel initialized: naming_service=" << namingService
              << ", load_balancer=" << loadBalancer;
    return true;
}

/**
 * @brief 构造函数
 *
 * 初始化 JobRuntime 和分发 Channel。
 *
 * @param channelOpts Channel 配置选项，nullptr 时使用生产默认值
 */
MasterService::MasterService(const DispatchChannelOptions* channelOpts)
    : m_jobRuntime(std::make_unique<JobRuntime>()) {
    // 初始化 JobRuntime
    if (!m_jobRuntime->Init("./config/workers.list")) {
        LOG(ERROR) << "Failed to initialize JobRuntime: ./config/workers.list";
    }

    // 设置 Channel 配置
    DispatchChannelOptions opts;
    if (channelOpts != nullptr) {
        opts = *channelOpts;
    }
    // 初始化分发 Channel
    if (!InitChannel("./config/workers.list", "rr",
                    opts.connectTimeoutMs, opts.timeoutMs, opts.maxRetry)) {
        LOG(ERROR) << "Failed to initialize dispatch channel";
    }
    LOG(INFO) << "MasterService started";
}

/**
 * @brief 析构函数
 *
 * 等待所有进行中的任务分发 bthread 完成。
 */
MasterService::~MasterService() {
    // 等待所有分发 bthread 完成
    while (m_runningBthreads.load() > 0) {
        bthread_usleep(1000);  // 休眠 1ms
    }
    LOG(INFO) << "MasterService stopped";
}

/**
 * @brief 任务分发 bthread 入口函数
 *
 * 同步调用 Worker 的 ExecuteTask RPC，更新任务状态。
 *
 * 执行流程：
 * 1. 创建 RPC 请求和响应对象
 * 2. 调用 Worker 的 ExecuteTask 方法
 * 3. 根据结果更新任务状态
 *
 * @param arg TaskDispatchCtx 指针（由 unique_ptr 管理）
 * @return nullptr
 */
void* MasterService::TaskRoutine(void* arg) {
    // 使用 unique_ptr 自动释放上下文
    std::unique_ptr<TaskDispatchCtx> ctx(static_cast<TaskDispatchCtx*>(arg));
    if (ctx == nullptr || ctx->self == nullptr) {
        return nullptr;
    }

    // 步骤 1：创建 RPC 请求和响应
    brpc::Controller cntl;
    dcp::v1::ExecuteTaskRequest req;
    dcp::v1::ExecuteTaskResponse resp;
    req.set_task_id(ctx->taskId);
    req.set_job_id(ctx->jobId);
    req.set_payload_json(ctx->payloadJson);

    // 步骤 2：调用 Worker 的 ExecuteTask 方法
    dcp::v1::WorkerService_Stub stub(ctx->channel);
    stub.ExecuteTask(&cntl, &req, &resp, nullptr);

    // 步骤 3：根据结果更新任务状态
    bool ok = !cntl.Failed() && resp.success();
    ctx->self->m_jobRuntime->CompleteTask(
        ctx->taskId, ok,
        ok ? resp.result_ref() : "",
        ok ? resp.result_message() : cntl.ErrorText());

    // 减少运行中的 bthread 计数
    ctx->self->m_runningBthreads.fetch_sub(1);
    return nullptr;
}

/**
 * @brief 提交作业
 *
 * 解析输入 payload，应用分片策略，创建任务并分发到 Worker。
 *
 * 执行流程：
 * 1. 验证输入 payload
 * 2. 解析分片策略（freqs、srcDepths、angles）
 * 3. 生成分片配置
 * 4. 创建作业和任务
 * 5. 为每个任务创建 bthread 分发
 *
 * @param inputPayload 输入 JSON 配置
 * @param requestId 请求追踪 ID
 * @param[out] response 响应对象
 */
void MasterService::SubmitJob(const std::string& inputPayload,
                               const std::string& requestId,
                               dcp::v1::SubmitJobResponse* response) {
    // 步骤 1：验证输入 payload
    std::string errorMsg;
    if (!ValidateInputPayload(inputPayload, &errorMsg)) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message(errorMsg);
        response->set_status("REJECTED");
        return;
    }

    // 步骤 2：解析分片策略
    std::vector<std::string> shardPayloads;
    try {
        auto baseConfig = nlohmann::json::parse(inputPayload);

        std::vector<double> freqs, srcDepths, angles;
        std::vector<std::string> strategyTypes;
        std::vector<std::string> rangeStrs;

        // 解析频率数组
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

        // 解析声源深度数组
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

        // 解析方位角数组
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

        // 步骤 3：生成分片配置
        ShardStrategy shardStrategy;
        if (strategyTypes.size() > 1) {
            // 多策略：笛卡尔积
            shardStrategy = ShardStrategyProcessor::ParseStrategies(strategyTypes, rangeStrs, 1);
        } else if (strategyTypes.size() == 1) {
            // 单策略
            shardStrategy = ShardStrategyProcessor::ParseStrategy(strategyTypes[0], rangeStrs[0], 1);
        }

        if (!shardStrategy.strategies.empty()) {
            auto shardConfigs = ShardStrategyProcessor::GenerateShards(shardStrategy, baseConfig, 1);
            for (auto& shard : shardConfigs) {
                shardPayloads.push_back(shard.dump());
            }
        }
    } catch (const std::exception&) {
        // JSON 解析失败，使用原始 payload
    }

    // 如果没有分片，使用原始 payload
    if (shardPayloads.empty()) {
        shardPayloads.push_back(inputPayload);
    }

    // 步骤 4：创建作业和任务
    m_jobRuntime->CreateJob(requestId, shardPayloads, response);
    if (response->code() != 0) {
        return;
    }

    // 步骤 5：查询任务列表并分发
    dcp::v1::QueryJobResponse queryResp;
    m_jobRuntime->QueryJob(response->job_id(), &queryResp);
    for (const auto& task : queryResp.tasks()) {
        // 先设置任务为 RUNNING 状态
        m_jobRuntime->SetTaskRunning(task.task_id());

        // 创建分发上下文
        auto* ctx = new TaskDispatchCtx;
        ctx->taskId = task.task_id();
        ctx->jobId = queryResp.job_id();
        ctx->payloadJson = m_jobRuntime->GetTaskPayload(task.task_id());
        ctx->channel = m_channel.get();
        ctx->self = this;

        // 创建 bthread 执行任务分发
        bthread_t tid;
        m_runningBthreads.fetch_add(1);
        if (bthread_start_background(&tid, nullptr, &MasterService::TaskRoutine, ctx) != 0) {
            // bthread 创建失败
            m_runningBthreads.fetch_sub(1);
            delete ctx;
            m_jobRuntime->CompleteTask(task.task_id(), false, "", "failed to start dispatch bthread");
        }
    }
}

/**
 * @brief 查询作业状态
 *
 * @param jobId 作业 ID
 * @param[out] response 响应对象
 */
void MasterService::QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response) {
    if (jobId.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("job_id is required");
        return;
    }
    m_jobRuntime->QueryJob(jobId, response);
}

/**
 * @brief 取消作业
 *
 * @param jobId 作业 ID
 * @param reason 取消原因（当前未使用）
 * @param[out] response 响应对象
 */
void MasterService::CancelJob(const std::string& jobId,
                               const std::string& reason,
                               dcp::v1::CancelJobResponse* response) {
    (void)reason;  // 当前未使用
    if (jobId.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("job_id is required");
        response->set_accepted(false);
        return;
    }
    m_jobRuntime->CancelJob(jobId, response);
}

/**
 * @brief 注册 Worker
 *
 * @param request 注册请求
 * @param[out] response 响应对象
 */
void MasterService::RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                                    dcp::v1::RegisterWorkerResponse* response) {
    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }
    m_jobRuntime->RegisterWorker(request, response);
}

/**
 * @brief 处理 Worker 心跳
 *
 * @param request 心跳请求
 * @param[out] response 响应对象
 */
void MasterService::Heartbeat(const dcp::v1::HeartbeatRequest& request,
                               dcp::v1::HeartbeatResponse* response) {
    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }
    m_jobRuntime->Heartbeat(request, response);
}

/**
 * @brief 注销 Worker
 *
 * @param request 注销请求
 * @param[out] response 响应对象
 */
void MasterService::UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                      dcp::v1::UnregisterWorkerResponse* response) {
    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }
    m_jobRuntime->UnregisterWorker(request, response);
    LOG(INFO) << "Worker unregistered: endpoint=" << request.endpoint();
}

/**
 * @brief 验证输入 payload
 *
 * 检查 payload 是否为有效的 JSON 对象字符串。
 *
 * @param payload 输入字符串
 * @param[out] errorMsg 错误消息
 * @return true 有效，false 无效
 */
bool MasterService::ValidateInputPayload(const std::string& payload, std::string* errorMsg) const {
    if (payload.empty()) {
        *errorMsg = "inputPayload is required";
        return false;
    }
    // 简单检查是否为 JSON 对象（以 { 开头，以 } 结尾）
    if (payload.front() != '{' || payload.back() != '}') {
        *errorMsg = "inputPayload must be JSON object string";
        return false;
    }
    return true;
}

}  // namespace dcp

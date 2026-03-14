/**
 * @file WorkerServiceImpl.cpp
 * @brief Worker 端 RPC 服务实现文件
 *
 * 实现 WorkerService 接口，处理 Master 下发的任务执行请求。
 */

#include "service/WorkerServiceImpl.h"

#include <fstream>
#include <iterator>

#include <brpc/closure_guard.h>

#include "utils/log.h"

namespace dcp {

/**
 * @brief 构造函数实现
 *
 * 初始化成员变量，记录创建日志。
 */
WorkerServiceImpl::WorkerServiceImpl(AlgorithmRegistry* registry, const std::string& outputDir)
    : m_registry(registry), m_outputDir(outputDir) {
    INFOLOG("WorkerServiceImpl created");
}

/**
 * @brief 析构函数实现
 *
 * 使用默认析构，成员变量均为非拥有指针，无需手动释放。
 */
WorkerServiceImpl::~WorkerServiceImpl() = default;

/**
 * @brief 执行任务
 *
 * 任务执行流程：
 * 1. 使用 ClosureGuard 确保 done 回调在方法返回时被调用
 * 2. 检查 AlgorithmRegistry 是否已初始化
 * 3. 按 algorithm 查找适配器，未找到返回 404
 * 4. 组装 TaskContext，调用 adapter->Execute
 * 5. 将执行结果填充到响应中
 *
 * @param controller RPC 控制器（未使用）
 * @param request 任务执行请求
 * @param response 任务执行响应
 * @param done 异步回调
 *
 * @note ClosureGuard 在析构时自动调用 done，确保 RPC 完成
 */
void WorkerServiceImpl::ExecuteTask(google::protobuf::RpcController* controller,
                                    const dcp::v1::ExecuteTaskRequest* request,
                                    dcp::v1::ExecuteTaskResponse* response,
                                    google::protobuf::Closure* done) {
    // controller 未使用，避免编译警告
    (void)controller;

    // ClosureGuard 确保 done 在方法返回时被调用，即使发生异常
    brpc::ClosureGuard guard(done);

    // 检查 AlgorithmRegistry 是否已初始化
    if (m_registry == nullptr) {
        ERRLOG("AlgorithmRegistry not initialized");
        response->set_code(500);
        response->set_message("algorithm registry not initialized");
        response->set_success(false);
        return;
    }

    // 按 algorithm 查找适配器
    AlgorithmAdapter* adapter = m_registry->Get(request->algorithm());
    if (adapter == nullptr) {
        ERRLOG("Unknown algorithm: %s", request->algorithm().c_str());
        response->set_code(404);
        response->set_message("unknown algorithm: " + request->algorithm());
        response->set_success(false);
        return;
    }

    // 组装 TaskContext 并执行
    TaskContext ctx;
    ctx.taskId = request->task_id();
    ctx.jobId = request->job_id();
    ctx.algorithm = request->algorithm();
    ctx.payloadJson = request->payload_json();
    ctx.outputDir = m_outputDir;

    AlgorithmRunResult result = adapter->Execute(ctx);

    response->set_code(result.success ? 0 : 1);
    response->set_message(result.success ? "ok" : "task failed");
    response->set_success(result.success);

    if (result.success && !result.resultRef.empty()) {
        std::ifstream ifs(result.resultRef, std::ios::binary);
        if (ifs.is_open()) {
            std::string content((std::istreambuf_iterator<char>(ifs)),
                                 std::istreambuf_iterator<char>());
            response->set_result_data(std::move(content));
        }
    }
}

}  // namespace dcp

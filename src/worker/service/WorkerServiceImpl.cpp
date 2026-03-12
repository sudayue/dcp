/**
 * @file WorkerServiceImpl.cpp
 * @brief Worker 端 RPC 服务实现文件
 *
 * 实现 WorkerService 接口，处理 Master 下发的任务执行请求。
 */

#include "service/WorkerServiceImpl.h"

#include <brpc/closure_guard.h>
#include <butil/logging.h>

namespace dcp {

/**
 * @brief 构造函数实现
 *
 * 初始化成员变量，记录创建日志。
 */
WorkerServiceImpl::WorkerServiceImpl(BellhopAdapter* bellhopAdapter, WorkerRuntime* runtime)
    : m_bellhopAdapter(bellhopAdapter),
      m_runtime(runtime) {
    LOG(INFO) << "WorkerServiceImpl created";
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
 * 2. 检查 BellhopAdapter 是否已初始化
 * 3. 调用 BellhopAdapter::RunTask 执行任务
 * 4. 将执行结果填充到响应中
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

    // 检查 BellhopAdapter 是否已初始化
    if (m_bellhopAdapter == nullptr) {
        LOG(ERROR) << "BellhopAdapter not initialized";
        response->set_code(500);
        response->set_message("bellhop adapter not initialized");
        response->set_success(false);
        response->set_result_message("adapter not initialized");
        return;
    }

    // 调用 BellhopAdapter 执行任务
    // task_id: 任务唯一标识，用于日志追踪
    // payload_json: 任务参数，JSON 格式
    BellhopRunResult runResult = m_bellhopAdapter->RunTask(request->task_id(), request->payload_json());

    // 填充响应结果
    // code: 0 表示成功，非 0 表示失败
    // success: 布尔值表示任务是否执行成功
    // result_ref: 执行结果引用（如文件路径等）
    // result_message: 执行结果消息或错误详情
    response->set_code(runResult.success ? 0 : 1);
    response->set_message(runResult.success ? "ok" : "task failed");
    response->set_success(runResult.success);
    response->set_result_ref(runResult.resultRef);
    response->set_result_message(runResult.message);
}

}  // namespace dcp

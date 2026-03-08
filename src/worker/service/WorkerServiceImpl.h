/**
 * @file WorkerServiceImpl.h
 * @brief Worker 端 RPC 服务实现头文件
 *
 * 本文件定义了 WorkerServiceImpl 类，作为薄 RPC 适配层接收 Manager 的任务推送。
 * 实际任务执行由 WorkerRuntime 统一处理。
 *
 * @see dcp::v1::WorkerRpcService
 * @see dcp::WorkerRuntime
 */

#ifndef DCP_WORKER_SERVICE_WORKER_SERVICE_IMPL_H
#define DCP_WORKER_SERVICE_WORKER_SERVICE_IMPL_H

#include <string>

#include "brpc/server.h"
#include "scheduler.pb.h"

namespace dcp {

// 前向声明
class WorkerRuntime;

/**
 * @class WorkerServiceImpl
 * @brief Worker 端 RPC 服务实现（薄适配层）
 *
 * 作为薄 RPC 适配层，只负责：
 * 1. 接收 Manager 的 ExecuteTask 调用
 * 2. 参数转换
 * 3. 立即响应
 *
 * 所有执行逻辑统一由 WorkerRuntime 处理，避免双重线程池和重复逻辑。
 */
class WorkerServiceImpl : public dcp::v1::WorkerService {
public:
    /**
     * @brief 构造函数
     * @param runtime WorkerRuntime 指针（非拥有）
     */
    explicit WorkerServiceImpl(WorkerRuntime* runtime);

    /**
     * @brief 析构函数
     */
    ~WorkerServiceImpl() override;

    /**
     * @brief 执行任务（Manager → Worker）
     *
     * RPC 接口：接收 Manager 的任务执行请求，提交给 WorkerRuntime 执行。
     * 立即返回 RPC 响应，不等待任务完成。
     *
     * @param controller RPC 控制器
     * @param request 执行任务请求
     * @param response 执行任务响应
     * @param done RPC 完成回调
     */
    void ExecuteTask(
        google::protobuf::RpcController* controller,
        const dcp::v1::ExecuteTaskRequest* request,
        dcp::v1::ExecuteTaskResponse* response,
        google::protobuf::Closure* done) override;

private:
    WorkerRuntime* m_runtime;  ///< WorkerRuntime 指针（非拥有）
};

}  // namespace dcp

#endif  // DCP_WORKER_SERVICE_WORKER_SERVICE_IMPL_H

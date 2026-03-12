/**
 * @file WorkerServiceImpl.h
 * @brief Worker 端 RPC 服务实现头文件
 *
 * WorkerServiceImpl 是 Worker 节点暴露给 Master 的 RPC 服务实现，
 * 接收 Master 下发的任务执行请求并调用 Bellhop 执行任务。
 *
 * @section design 设计概述
 *
 * WorkerServiceImpl 作为薄适配层，主要职责：
 * - 接收 Master 通过 RPC 下发的任务执行请求
 * - 委托 BellhopAdapter 执行具体任务
 * - 返回执行结果给 Master
 *
 * @section threading 线程模型
 *
 * 该服务由 brpc Server 托管，每个请求在独立的 bthread 中处理，
 * 因此实现必须是线程安全的。
 *
 * @see dcp::BellhopAdapter
 * @see dcp::WorkerRuntime
 */

#ifndef DCP_WORKER_SERVICE_WORKER_SERVICE_IMPL_H
#define DCP_WORKER_SERVICE_WORKER_SERVICE_IMPL_H

#include <string>

#include <brpc/server.h>

#include "adapter/BellhopAdapter.h"
#include "scheduler.pb.h"

namespace dcp {

class WorkerRuntime;  ///< 前向声明，Worker 运行时核心

/**
 * @class WorkerServiceImpl
 * @brief Worker 端 RPC 服务实现
 *
 * 实现 WorkerService 接口，处理 Master 下发的任务执行请求。
 * 作为薄适配层，将请求委托给 BellhopAdapter 处理。
 */
class WorkerServiceImpl : public dcp::v1::WorkerService {
public:
    /**
     * @brief 构造函数
     *
     * @param bellhopAdapter Bellhop 适配器，用于执行任务，非拥有指针
     * @param runtime Worker 运行时（预留，用于状态查询），非拥有指针
     */
    explicit WorkerServiceImpl(BellhopAdapter* bellhopAdapter, WorkerRuntime* runtime = nullptr);

    /**
     * @brief 析构函数
     */
    ~WorkerServiceImpl() override;

    /**
     * @brief 执行任务
     *
     * 接收 Master 下发的任务执行请求，委托 BellhopAdapter 执行任务。
     *
     * @param controller RPC 控制器（未使用）
     * @param request 任务执行请求，包含 task_id 和 payload_json
     * @param response 任务执行响应，包含执行结果
     * @param done 异步回调，必须在方法结束时调用
     *
     * @note 该方法在 bthread 中执行，必须线程安全
     * @note 使用 ClosureGuard 确保回调被调用
     */
    void ExecuteTask(google::protobuf::RpcController* controller,
                     const dcp::v1::ExecuteTaskRequest* request,
                     dcp::v1::ExecuteTaskResponse* response,
                     google::protobuf::Closure* done) override;

private:
    BellhopAdapter* m_bellhopAdapter;  ///< Bellhop 适配器，非拥有指针，用于执行任务
    WorkerRuntime* m_runtime;          ///< Worker 运行时，非拥有指针，预留扩展
};

}  // namespace dcp

#endif  // DCP_WORKER_SERVICE_WORKER_SERVICE_IMPL_H

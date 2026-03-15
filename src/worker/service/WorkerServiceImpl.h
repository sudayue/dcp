/**
 * @file WorkerServiceImpl.h
 * @brief Worker 端 RPC 服务实现头文件
 *
 * WorkerServiceImpl 是 Worker 节点暴露给 Master 的 RPC 服务实现，
 * 接收 Master 下发的任务执行请求，根据 algorithm 字段通过 PluginLoader
 * 调用对应插件的 compute 函数。
 *
 * @section design 设计概述
 *
 * WorkerServiceImpl 作为薄适配层，主要职责：
 * - 接收 Master 通过 RPC 下发的任务执行请求
 * - 将 payloadJson 透传给 PluginLoader::Compute
 * - 返回执行结果给 Master
 *
 * @section threading 线程模型
 *
 * 该服务由 brpc Server 托管，每个请求在独立的 bthread 中处理，
 * 因此实现必须是线程安全的。
 *
 * @see dcp::PluginLoader
 */

#ifndef DCP_WORKER_SERVICE_WORKER_SERVICE_IMPL_H
#define DCP_WORKER_SERVICE_WORKER_SERVICE_IMPL_H

#include <string>

#include <brpc/server.h>

#include "plugin/PluginLoader.h"
#include "scheduler.pb.h"

namespace dcp {

/**
 * @class WorkerServiceImpl
 * @brief Worker 端 RPC 服务实现
 *
 * 实现 WorkerService 接口，处理 Master 下发的任务执行请求。
 * 根据 algorithm 字段通过 PluginLoader 调用对应插件。
 */
class WorkerServiceImpl : public dcp::v1::WorkerService {
public:
    /**
     * @brief 构造函数
     *
     * @param pluginLoader 算法插件加载器，非拥有指针
     * @param outputDir 框架分配的输出目录，用于任务执行
     */
    WorkerServiceImpl(PluginLoader* pluginLoader, const std::string& outputDir);

    /**
     * @brief 析构函数
     */
    ~WorkerServiceImpl() override;

    /**
     * @brief 执行任务
     *
     * 根据 request->algorithm() 查找适配器，组装 TaskContext 并执行。
     *
     * @param controller RPC 控制器（未使用）
     * @param request 任务执行请求，包含 task_id、job_id、payload_json、algorithm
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
    PluginLoader* m_pluginLoader;   ///< 算法插件加载器，非拥有指针
    std::string m_outputDir;        ///< 框架分配的输出目录
};

}  // namespace dcp

#endif  // DCP_WORKER_SERVICE_WORKER_SERVICE_IMPL_H

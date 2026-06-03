/**
 * @file WorkerServiceImpl.h
 * @brief Worker 端 RPC 服务实现头文件
 *
 * WorkerServiceImpl 是 Worker 节点暴露给 Master 的 RPC 服务实现，
 * 接收 Master 下发的作业执行请求，根据 algorithm 字段通过 PluginRuntime
 * 调用对应插件进程。
 *
 * @section design 设计概述
 *
 * WorkerServiceImpl 作为薄适配层，主要职责：
 * - 接收 Master 通过 RPC 下发的任务执行请求
 * - 将 payload(Any) 透传给 PluginRuntime::Execute
 * - 返回执行结果给 Master
 *
 * @section threading 线程模型
 *
 * 该服务由 brpc Server 托管，每个请求在独立的 bthread 中处理，
 * 因此实现必须是线程安全的。
 *
 * @see dcp::PluginRuntime
 */

#ifndef DCP_WORKER_SERVICE_WORKER_SERVICE_IMPL_H
#define DCP_WORKER_SERVICE_WORKER_SERVICE_IMPL_H

#include <functional>
#include <string>

#include <brpc/server.h>

#include "plugin/PluginRuntime.h"
#include "plugin_runtime.pb.h"
#include "scheduler.pb.h"

namespace dcp {

/**
 * @class WorkerServiceImpl
 * @brief Worker 端 RPC 服务实现
 *
 * 实现 WorkerService 接口，处理 Master 下发的作业执行请求。
 * 根据 algorithm 字段通过 PluginRuntime 调用对应插件。
 */
class WorkerServiceImpl : public dcp::v1::WorkerService {
public:
    /**
     * @brief 构造函数
     *
     * @param pluginRuntime 算法插件运行时，非拥有指针
     */
    explicit WorkerServiceImpl(PluginRuntime* pluginRuntime);

    /**
     * @brief 析构函数
     */
    ~WorkerServiceImpl() override;

    /**
     * @brief 执行作业
     *
     * 根据 request->algorithm() 查找插件并执行。
     *
     * @param controller RPC 控制器（未使用）
     * @param request 作业执行请求，包含 job_id、payload(Any)、algorithm
     * @param response 作业执行响应，包含执行结果(Any)
     * @param done 异步回调，必须在方法结束时调用
     *
     * @note 该方法在 bthread 中执行，必须线程安全
     * @note 使用 ClosureGuard 确保回调被调用
     */
    void ExecuteJob(google::protobuf::RpcController* controller,
                    const dcp::v1::ExecuteJobRequest* request,
                    dcp::v1::ExecuteJobResponse* response,
                     google::protobuf::Closure* done) override;

    // ========== 插件管理 ==========

    /// RPC 动态加载插件（Worker → PluginRuntime）
    void LoadPlugin(google::protobuf::RpcController* controller,
                    const dcp::v1::LoadPluginRequest* request,
                    dcp::v1::LoadPluginResponse* response,
                    google::protobuf::Closure* done) override;

    /// RPC 动态卸载插件
    void UnloadPlugin(google::protobuf::RpcController* controller,
                      const dcp::v1::UnloadPluginRequest* request,
                      dcp::v1::UnloadPluginResponse* response,
                      google::protobuf::Closure* done) override;

    /// RPC 列出已加载插件
    void ListPlugins(google::protobuf::RpcController* controller,
                     const dcp::v1::ListPluginsRequest* request,
                     dcp::v1::ListPluginsResponse* response,
                     google::protobuf::Closure* done) override;

    /// 设置插件变更回调（Worker 重注册用）
    void SetOnPluginsChanged(std::function<void()> callback) {
        m_onPluginsChanged = std::move(callback);
    }

private:
    PluginRuntime* m_pluginRuntime; ///< 算法插件运行时，非拥有指针
    std::function<void()> m_onPluginsChanged;
};

}  // namespace dcp

#endif  // DCP_WORKER_SERVICE_WORKER_SERVICE_IMPL_H

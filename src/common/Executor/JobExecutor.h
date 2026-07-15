/**
 * @file JobExecutor.h
 * @brief 作业执行器抽象接口
 *
 * 定义作业执行的抽象接口，支持不同的执行模式：
 * - RpcJobExecutor：通过 brpc 调用远程 Worker（分布式模式）
 * - WorkerComponent：单机模式下直接作为执行器注入 Master（同进程，模型 B 自注册）
 *
 * @see MasterServiceImpl
 * @see PluginRuntime
 */

#ifndef DCP_COMMON_EXECUTOR_JOB_EXECUTOR_H
#define DCP_COMMON_EXECUTOR_JOB_EXECUTOR_H

#include <string>
#include <vector>

#include "plugin_runtime.pb.h"
#include "scheduler.pb.h"

namespace dcp {

/**
 * @class JobExecutor
 * @brief 作业执行器抽象接口
 *
 * 定义作业执行的统一接口，由具体实现决定执行方式：
 * - RpcJobExecutor：通过 brpc 调用远程 Worker（分布式模式）
 * - WorkerComponent：单机模式下直接作为执行器注入 Master（同进程，模型 B 自注册）
 *
 * @note 调用方始终使用 PluginExecuteRequest/PluginExecuteResponse 作为实际类型。
 */
class JobExecutor {
public:
    virtual ~JobExecutor() = default;

    virtual bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                         dcp::plugin::v1::PluginExecuteResponse* response) = 0;

    /**
     * @brief 列出所有支持的算法
     *
     * 默认返回空。WorkerComponent（standalone）覆盖为插件注册表的算法；
     * RpcJobExecutor 沿用默认空；分布式算法由 Master 的 WorkerPluginDirectory 聚合。
     */
    virtual std::vector<std::string> ListAlgorithms() const { return {}; }

    /**
     * @brief 列出所有已注册插件的完整信息（含 model_info.json）
     *
     * standalone 模式委托给 WorkerComponent；distributed 模式由 Master 快照目录聚合后
     * 通过 RpcJobExecutor 的元数据 Provider 返回。
     * 与 ListAlgorithms 职责不同，不互相替代。
     */
    virtual std::vector<dcp::v1::PluginInfo> GetPluginsInfo() const = 0;
};

}  // namespace dcp

#endif  // DCP_COMMON_EXECUTOR_JOB_EXECUTOR_H

/**
 * @file JobExecutor.h
 * @brief 作业执行器抽象接口
 *
 * 定义作业执行的抽象接口，支持不同的执行模式：
 * - RpcJobExecutor：通过 brpc 调用远程 Worker（分布式模式）
 * - LocalJobExecutor：直接调用本地算法库（单机模式）
 *
 * @see MasterServiceImpl
 * @see PluginRuntime
 */

#ifndef DCP_COMMON_EXECUTOR_JOB_EXECUTOR_H
#define DCP_COMMON_EXECUTOR_JOB_EXECUTOR_H

#include <string>
#include <vector>

#include "plugin/PluginMetaStore.h"
#include "plugin_runtime.pb.h"

namespace dcp {

/**
 * @class JobExecutor
 * @brief 作业执行器抽象接口
 *
 * 定义作业执行的统一接口，由具体实现决定执行方式：
 * - RpcJobExecutor：通过 brpc 调用远程 Worker（分布式模式）
 * - LocalJobExecutor：直接调用本地算法库（单机模式）
 *
 * @note 调用方始终使用 PluginExecuteRequest/PluginExecuteResponse 作为实际类型。
 */
class JobExecutor {
public:
    virtual ~JobExecutor() = default;

    virtual bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                         dcp::plugin::v1::PluginExecuteResponse* response) = 0;

    /**
     * @brief 检查是否支持指定算法
     *
     * @note LocalJobExecutor 委托给 PluginRuntime；RpcJobExecutor 始终返回 true（由远端判断）。
     */
    virtual bool HasAlgorithm(const std::string& algorithm) const = 0;

    /**
     * @brief 列出所有支持的算法
     *
     * @note LocalJobExecutor 委托给 PluginRuntime；RpcJobExecutor 返回空列表（由其他接口查询）。
     */
    virtual std::vector<std::string> ListAlgorithms() const = 0;

    /**
     * @brief 列出所有 ZIP 插件的元数据（含 model_info.json）
     *
     * standalone 模式委托给 WorkerComponent；distributed 模式返回空（TODO）。
     * 与 ListAlgorithms 职责不同，不互相替代。
     */
    virtual std::vector<PluginMeta> ListModelMetas() const = 0;
};

}  // namespace dcp

#endif  // DCP_COMMON_EXECUTOR_JOB_EXECUTOR_H

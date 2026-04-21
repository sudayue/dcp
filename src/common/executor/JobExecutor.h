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

#include <google/protobuf/message.h>

#include "plugin_runtime.pb.h"

namespace dcp {

/**
 * @class JobExecutor
 * @brief 作业执行器抽象接口
 *
 * 定义作业执行的统一接口，由具体实现决定执行方式：
 * - RPC 调用远程 Worker
 * - 本地直接调用算法库
 * - 其他方式（如容器、进程池等）
 */
class JobExecutor {
public:
    virtual ~JobExecutor() = default;

    /**
     * @brief 执行作业
     *
     * @param request 算法执行请求（实际类型由算法工厂决定，默认 PluginExecuteRequest）
     * @param response 算法执行响应（实际类型由算法工厂决定，默认 PluginExecuteResponse）
     * @return true 执行完成（需检查 response），false 执行失败
     */
    virtual bool Execute(const google::protobuf::Message* request,
                         google::protobuf::Message* response) = 0;

    /**
     * @brief 检查算法是否可用
     */
    virtual bool HasAlgorithm(const std::string& algorithm) const = 0;

    /**
     * @brief 获取支持的算法列表
     */
    virtual std::vector<std::string> ListAlgorithms() const = 0;
};

}  // namespace dcp

#endif  // DCP_COMMON_EXECUTOR_JOB_EXECUTOR_H

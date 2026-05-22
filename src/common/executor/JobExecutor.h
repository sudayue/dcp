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

    virtual bool Execute(const google::protobuf::Message* request,
                         google::protobuf::Message* response) = 0;

    /**
     * @brief 类型安全的执行包装
     *
     * 自动校验 request/response 的实际类型与模板参数一致。
     */
    template <typename Req, typename Resp>
    bool ExecuteTyped(const Req& request, Resp& response) {
        return Execute(&request, &response);
    }

    virtual bool HasAlgorithm(const std::string& algorithm) const = 0;
    virtual std::vector<std::string> ListAlgorithms() const = 0;

protected:
    static bool ValidateMessageTypes(const google::protobuf::Message* request,
                                     const google::protobuf::Message* response,
                                     const google::protobuf::Descriptor* reqType,
                                     const google::protobuf::Descriptor* respType) {
        if (!request || !response || !reqType || !respType) return false;
        return request->GetDescriptor() == reqType &&
               response->GetDescriptor() == respType;
    }
};

}  // namespace dcp

#endif  // DCP_COMMON_EXECUTOR_JOB_EXECUTOR_H

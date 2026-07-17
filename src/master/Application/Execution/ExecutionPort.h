/**
 * @file ExecutionPort.h
 * @brief Master 作业执行应用接口
 */

#ifndef DCP_MASTER_APPLICATION_EXECUTION_EXECUTION_PORT_H
#define DCP_MASTER_APPLICATION_EXECUTION_EXECUTION_PORT_H

#include "plugin_runtime.pb.h"

namespace dcp {

/**
 * @class ExecutionPort
 * @brief 执行已解析到 Plugin ID 的作业
 */
class ExecutionPort
{
public:
    virtual ~ExecutionPort() = default;

    /**
     * @brief 执行已解析为 Plugin ID 的作业
     * @param request 仅含 plugin_id 路由的执行请求
     * @param response 执行响应输出
     * @return 请求是否成功到达执行端；业务结果由 response.code 表示
     */
    virtual bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                         dcp::plugin::v1::PluginExecuteResponse* response) = 0;
};

}  // namespace dcp

#endif  // DCP_MASTER_APPLICATION_EXECUTION_EXECUTION_PORT_H

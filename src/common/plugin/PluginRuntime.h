/**
 * @file PluginRuntime.h
 * @brief Worker 与插件运行时交互的抽象接口
 *
 * 模型 B（插件自注册）下，Worker 侧通过 RegisterModel RPC 接收插件上报的
 * model_id → port 路由信息。PluginRuntime 只保留执行与查询能力，不再承担
 * 插件进程的生命周期管理。
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_H
#define DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_H

#include <string>
#include <vector>

#include "plugin_runtime.pb.h"

namespace dcp {

/**
 * 插件运行时抽象：Worker 侧持有 model_id/function → port 路由表后，
 * 对外提供算法存在性查询与执行入口。
 */
class PluginRuntime {
public:
    virtual ~PluginRuntime() = default;

    /**
     * 对指定算法执行一次计算；request/response 不可为 nullptr。
     * 成功返回 true 时仍应检查 response 中的 code 是否为业务成功。
     *
     * @param request 算法执行请求
     * @param response 算法执行响应
     * @return true RPC 传输完成（需检查 response），false 传输层失败
     */
    virtual bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                         dcp::plugin::v1::PluginExecuteResponse* response) = 0;

    /// 检查指定算法/功能是否已被注册
    virtual bool HasAlgorithm(const std::string& algorithm) const = 0;

    /// 列出所有已注册的算法/功能名
    virtual std::vector<std::string> ListAlgorithms() const = 0;

    /**
     * @brief 停止运行时并释放资源
     *
     * 模型 B 下主要负责清空路由表与缓存的 brpc Channel。
     */
    virtual void StopAll() = 0;
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_H

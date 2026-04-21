/**
 * @file PluginRuntime.h
 * @brief Worker 与插件运行时交互的抽象接口
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_H
#define DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_H

#include <string>
#include <vector>

#include <google/protobuf/message.h>

#include "plugin_runtime.pb.h"

namespace dcp {

/**
 * 插件运行时抽象：典型生命周期为
 * LoadFromDirectory →（HasAlgorithm / ListAlgorithms / Execute）→ StopAll。
 * 具体实现由 PluginRuntimeManager 完成（子进程 + brpc）。
 */
class PluginRuntime {
public:
    virtual ~PluginRuntime() = default;

    /**
     * @brief 扫描 pluginRootDir，拉起各插件进程并完成 Handshake
     */
    virtual bool LoadFromDirectory(const std::string& pluginRootDir) = 0;
    /**
     * @brief 停止所有插件子进程并释放资源
     */
    virtual void StopAll() = 0;
    virtual bool HasAlgorithm(const std::string& algorithm) const = 0;
    virtual std::vector<std::string> ListAlgorithms() const = 0;
    /**
     * 对指定算法执行一次计算；request/response 不可为 nullptr。
     * 成功返回 true 时仍应检查 response 中的 code 是否为业务成功。
     *
     * @param request 算法执行请求（实际类型由算法工厂决定，默认 PluginExecuteRequest）
     * @param response 算法执行响应（实际类型由算法工厂决定，默认 PluginExecuteResponse）
     * @return true RPC 传输完成（需检查 response），false 传输层失败
     */
    virtual bool Execute(const google::protobuf::Message* request,
                         google::protobuf::Message* response) = 0;
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_H

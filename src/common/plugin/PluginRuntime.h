/**
 * @file PluginRuntime.h
 * @brief Worker 与插件运行时交互的抽象接口
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_H
#define DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_H

#include <string>
#include <vector>

#include "plugin_runtime.pb.h"

namespace dcp {

/**
 * Execute 调用的结果载体，与 PluginExecuteResponse 字段对齐。
 * code/message 为业务或传输层状态；resultType 与 resultData/resultPath/resultFilename
 * 的组合含义见 plugin_runtime.proto 中 PluginExecuteResponse。
 */
struct PluginExecutionResult {
    int code = 0;
    std::string message;
    dcp::plugin::v1::PluginResultType resultType =
        dcp::plugin::v1::PLUGIN_RESULT_TYPE_UNSPECIFIED;
    std::string resultData;
    std::string resultPath;
    std::string resultFilename;
};

/**
 * 插件运行时抽象：典型生命周期为
 * LoadFromDirectory →（HasAlgorithm / ListAlgorithms / Execute）→ StopAll。
 * 具体实现由 PluginRuntimeManager 完成（子进程 + brpc）。
 */
class PluginRuntime {
public:
    virtual ~PluginRuntime() = default;

    /** 扫描 pluginRootDir，拉起各插件进程并完成 Handshake */
    virtual bool LoadFromDirectory(const std::string& pluginRootDir) = 0;
    /** 停止所有插件子进程并释放资源 */
    virtual void StopAll() = 0;
    virtual bool HasAlgorithm(const std::string& algorithm) const = 0;
    virtual std::vector<std::string> ListAlgorithms() const = 0;
    /**
     * 对指定算法执行一次计算；result 不可为 nullptr。
     * 成功返回 true 时仍应检查 result->code 是否为业务成功。
     */
    virtual bool Execute(const std::string& algorithm,
                         const std::string& requestId,
                         const std::string& payloadJson,
                         const std::string& outputDir,
                         PluginExecutionResult* result) = 0;
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_H

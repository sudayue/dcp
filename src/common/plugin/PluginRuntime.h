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

struct PluginExecutionResult {
    int code = 0;
    std::string message;
    dcp::plugin::v1::PluginResultType resultType =
        dcp::plugin::v1::PLUGIN_RESULT_TYPE_UNSPECIFIED;
    std::string resultData;
    std::string resultPath;
    std::string resultFilename;
};

class PluginRuntime {
public:
    virtual ~PluginRuntime() = default;

    virtual bool LoadFromDirectory(const std::string& pluginRootDir) = 0;
    virtual void StopAll() = 0;
    virtual bool HasAlgorithm(const std::string& algorithm) const = 0;
    virtual std::vector<std::string> ListAlgorithms() const = 0;
    virtual bool Execute(const std::string& algorithm,
                         const std::string& requestId,
                         const std::string& payloadJson,
                         const std::string& outputDir,
                         PluginExecutionResult* result) = 0;
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_H

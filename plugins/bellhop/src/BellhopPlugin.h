/**
 * @file BellhopPlugin.h
 * @brief Bellhop 插件 IPlugin 实现
 *
 * 将 Bellhop 声学计算算法封装为标准 IPlugin 接口，供框架通过
 * PluginRuntimeDylib（dlopen）或 PluginHost（独立进程）加载。
 */

#ifndef DCP_PLUGINS_BELLHOP_BELLHOP_PLUGIN_H
#define DCP_PLUGINS_BELLHOP_BELLHOP_PLUGIN_H

#include <memory>
#include <string>

#include "plugin/IPlugin.h"
#include "plugin/PluginManifest.h"

class ThreadPool;

namespace dcp {

class BellhopPlugin : public IPlugin {
public:
    explicit BellhopPlugin(const PluginManifest& manifest);
    ~BellhopPlugin();

    const PluginManifest& GetManifest() const override;
    int Initialize() override;
    int Execute(const ExecutionContext& ctx, ExecutionResult* result) override;
    bool IsHealthy() const override;

private:
    int RunBellhopCompute(const std::string& payloadJson,
                          const std::string& outputDir,
                          std::string* outputPath,
                          std::string* outputFilename);

    PluginManifest m_manifest;
    std::string m_baseOutputDir;
    std::unique_ptr<ThreadPool> m_threadPool;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_BELLHOP_BELLHOP_PLUGIN_H

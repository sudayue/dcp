/**
 * @file BellhopPlugin.h
 * @brief Bellhop 插件 IPlugin 实现
 *
 * 将 Bellhop 声学计算算法封装为标准 IPlugin 接口，供框架通过
 * PluginRuntimeDylib（dlopen）或 PluginHost（独立进程）加载。
 * 序列化逻辑由 bellhop_core 的 export_result 负责，插件仅调用并读取结果。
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
    /**
     * @brief 执行 Bellhop 计算并读取结果
     * @param payloadJson  JSON 格式的计算参数
     * @param outputDir  输出目录
     * @param[out] resultContent  结果文件内容
     * @param[out] errorMessage  失败时的详细错误描述
     * @return 错误码，0 表示成功
     */
    int RunBellhopCompute(const std::string& payloadJson, const std::string& outputDir,
                          std::string& resultContent, std::string* errorMessage);

    PluginManifest m_manifest;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_BELLHOP_BELLHOP_PLUGIN_H

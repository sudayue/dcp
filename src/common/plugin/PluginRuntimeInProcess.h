/**
 * @file PluginRuntimeInProcess.h
 * @brief 进程内插件运行时实现
 *
 * 单机模式下直接调用算法库，无进程隔离。
 * 复用 PluginRuntime 接口，与 PluginRuntimeManager 实现可互换。
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_IN_PROCESS_H
#define DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_IN_PROCESS_H

#include "PluginRuntime.h"

namespace dcp {

/**
 * @class PluginRuntimeInProcess
 * @brief 进程内插件运行时
 *
 * 实现 PluginRuntime 接口，在当前进程内直接调用算法。
 * 通过 AlgorithmRegistry 查找已注册的算法并执行。
 *
 * 与 PluginRuntimeManager（独立进程模式）相比：
 * - 无进程隔离，算法崩溃会影响主进程
 * - 无 RPC 开销，延迟最低
 * - 适合开发测试和轻量部署场景
 *
 * @see PluginRuntime
 * @see PluginRuntimeManager
 * @see AlgorithmRegistry
 */
class PluginRuntimeInProcess : public PluginRuntime {
public:
    PluginRuntimeInProcess() = default;
    ~PluginRuntimeInProcess() override = default;

    /**
     * @brief 加载算法
     *
     * 单机模式下算法已通过静态注册，此方法仅检查注册表是否非空。
     *
     * @param pluginRootDir 忽略，保留参数兼容性
     * @return true 存在已注册算法，false 无算法
     */
    bool LoadFromDirectory(const std::string& pluginRootDir) override;

    /**
     * @brief 停止所有算法
     *
     * 单机模式下无实际操作，仅重置加载状态。
     */
    void StopAll() override;

    /**
     * @brief 检查算法是否存在
     */
    bool HasAlgorithm(const std::string& algorithm) const override;

    /**
     * @brief 列出所有算法
     */
    std::vector<std::string> ListAlgorithms() const override;

    /**
     * @brief 执行算法
     *
     * 从 AlgorithmRegistry 查找算法并直接调用执行函数。
     *
     * @param algorithm 算法名称
     * @param requestId 请求 ID
     * @param payloadJson 输入 JSON
     * @param outputDir 输出目录
     * @param result [out] 执行结果
     * @return true 执行完成（需检查 result->code），false 找不到算法
     */
    bool Execute(const std::string& algorithm,
                 const std::string& requestId,
                 const std::string& payloadJson,
                 const std::string& outputDir,
                 PluginExecutionResult* result) override;

private:
    bool m_loaded = false;
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_IN_PROCESS_H

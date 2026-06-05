/**
 * @file GenericDylibPlugin.h
 * @brief 通用动态库插件 — 通过 PluginManifest 自举，dlopen/dlsym 算法 .so
 *
 * 约定：PluginManifest 中须包含：
 *   - library: 算法 .so 文件名（相对于 pluginBaseDir/lib/）
 *   - calcFunctionName: 算法入口函数名（extern "C" 导出）
 *
 * 运行时流程：
 *   构造 → 接收 PluginManifest（调用方已从 plugin.yaml 或 model_info.json 构建完成）
 *   Initialize → dlopen 算法 .so → dlsym 入口函数
 *   Execute → 调用入口函数(input_json) → output_json
 *   析构 → dlclose
 *
 * 算法入口函数签名（所有插件统一）：
 *   int FuncName(const std::string& input, std::string& output);
 */

#ifndef DCP_COMMON_PLUGIN_GENERIC_DYLIB_PLUGIN_H
#define DCP_COMMON_PLUGIN_GENERIC_DYLIB_PLUGIN_H

#include <string>

#include "plugin/IPlugin.h"

namespace dcp {

/**
 * @brief 通用动态库插件实现 — 被编译进每个插件 .so 中
 *
 * 零 I/O 构造：接收已构建完整的 PluginManifest，不读任何文件。
 *
 * 运行时路径：
 *   dcp_PluginHost → dlopen(插件 .so) → DCPCreatePlugin → Initialize() → dlopen(算法 .so)
 *
 * 本类与 DylibLoader 编译在同一 .so 内，符号自包含，无需宿主导出。
 */
class GenericDylibPlugin : public IPlugin {
public:
    /**
     * @brief 构造函数，直接使用传入的 PluginManifest
     * @param manifest 调用方已构建完整的插件清单（含 pluginBaseDir、library、calcFunctionName）
     */
    explicit GenericDylibPlugin(const PluginManifest& manifest);
    ~GenericDylibPlugin() override;

    const PluginManifest& GetManifest() const override;

    /// dlopen 算法 .so 并 dlsym 入口函数
    int Initialize() override;

    /// 调用算法入口函数执行计算
    int Execute(const ExecutionContext& ctx, ExecutionResult* result) override;

    /// 检查 .so 句柄和函数指针是否有效
    bool IsHealthy() const override;

private:
    PluginManifest m_manifest;              ///< 插件 manifest
    void* m_dlHandle = nullptr;             ///< dlopen 句柄

    /// 算法入口函数指针类型（所有插件统一签名：input → output → 返回0成功）
    using CalcFunc = int (*)(const std::string& input, std::string& output);
    CalcFunc m_calcFunc = nullptr;          ///< 算法计算函数指针

    bool m_initialized = false;             ///< 是否已完成初始化
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_GENERIC_DYLIB_PLUGIN_H

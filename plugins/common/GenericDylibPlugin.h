/**
 * @file GenericDylibPlugin.h
 * @brief 通用动态库插件 — 零代码适配 model_info.json 自描述的算法库
 *
 * 约定：插件目录下须包含 model_info.json，其中声明：
 *   - name: 插件标识（映射为 plugin_id）
 *   - version: 版本号
 *   - calc_function_name: 算法入口函数名（extern "C" 导出）
 *   - dynamic_link_lib_name: 算法 .so 文件名
 *   - function: 算法功能列表（映射为 algorithms）
 *   - institution: 机构名（映射为 display_name）
 *
 * 运行时流程：
 *   构造 → 读取 model_info.json → 填充 PluginManifest
 *   Initialize → dlopen 算法 .so → dlsym 入口函数
 *   Execute → 调用入口函数(input_json) → output_json
 *   析构 → dlclose
 *
 * 算法入口函数签名（所有插件统一）：
 *   int FuncName(const std::string& input, std::string& output);
 */

#pragma once

#include <string>

#include "plugin/IPlugin.h"

namespace dcp {

class GenericDylibPlugin : public IPlugin {
public:
    /**
     * @param pluginBaseDir 插件包根目录（model_info.json 所在目录）
     */
    explicit GenericDylibPlugin(const std::string& pluginBaseDir);
    ~GenericDylibPlugin() override;

    const PluginManifest& GetManifest() const override;
    int Initialize() override;
    int Execute(const ExecutionContext& ctx, ExecutionResult* result) override;
    bool IsHealthy() const override;

private:
    // 从 model_info.json 加载元信息填充 m_manifest
    bool LoadModelInfo(const std::string& pluginBaseDir);

    PluginManifest m_manifest;
    void* m_dlHandle = nullptr;

    // 算法入口函数指针类型（所有插件统一签名）
    using CalcFunc = int (*)(const std::string& input, std::string& output);
    CalcFunc m_calcFunc = nullptr;

    std::string m_pluginBaseDir;
    bool m_initialized = false;
};

}  // namespace dcp

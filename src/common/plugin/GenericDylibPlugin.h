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

#ifndef DCP_COMMON_PLUGIN_GENERIC_DYLIB_PLUGIN_H
#define DCP_COMMON_PLUGIN_GENERIC_DYLIB_PLUGIN_H

#include <string>

#include <nlohmann/json.hpp>

#include "plugin/IPlugin.h"

namespace dcp {

/**
 * @brief 通用动态库插件实现
 *
 * 零代码适配：读取 model_info.json 自描述，dlopen 算法 .so，通过统一签名调用。
 */
class GenericDylibPlugin : public IPlugin {
public:
    /**
     * @brief 构造函数，解析 model_info.json 填充 manifest
     * @param pluginBaseDir 插件包根目录（model_info.json 所在目录）
     */
    explicit GenericDylibPlugin(const std::string& pluginBaseDir);
    ~GenericDylibPlugin() override;

    const PluginManifest& GetManifest() const override;

    /// dlopen 算法 .so 并 dlsym 入口函数
    int Initialize() override;

    /// 调用算法入口函数执行计算
    int Execute(const ExecutionContext& ctx, ExecutionResult* result) override;

    /// 检查 .so 句柄和函数指针是否有效
    bool IsHealthy() const override;

private:
    PluginManifest m_manifest;
    void* m_dlHandle = nullptr;

    // 算法入口函数指针类型（所有插件统一签名）
    using CalcFunc = int (*)(const std::string& input, std::string& output);
    CalcFunc m_calcFunc = nullptr;

    std::string m_pluginBaseDir;
    bool m_initialized = false;
    nlohmann::json m_modelInfo;  // model_info.json 解析缓存，构造时填充避免 Initialize 重复 I/O
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_GENERIC_DYLIB_PLUGIN_H

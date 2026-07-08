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
 * 算法入口函数签名（由 manifest.calcFuncSignature 决定）：
 *   - string_ref（默认）：int FuncName(const std::string& input, std::string& output);
 *   - cstr：int FuncName(const char* input, char** output);
 *     算法负责 *output 的分配（malloc 语义），由宿主在 Execute 完成后 free。
 *     因此算法必须使用与宿主一致的分配器（同一 CRT / 同一 malloc 实现），
 *     否则跨分配器 free 会导致内存损坏。成功(rc==0)与失败(rc!=0)路径均由宿主释放。
 */

#ifndef DCP_PLUGIN_MODEL_MANAGER_LOADER_GENERIC_DYLIB_PLUGIN_H
#define DCP_PLUGIN_MODEL_MANAGER_LOADER_GENERIC_DYLIB_PLUGIN_H

#include <string>

#include "plugins/IPlugin.h"

namespace dcp {

/**
 * @brief 通用动态库插件实现 — 被编译进每个插件 .so 中
 *
 * 零 I/O 构造：接收已构建完整的 PluginManifest，不读任何文件。
 *
 * 运行时路径：
 *   dcp_model_manager → dlopen(插件 .so) → DCPCreatePlugin → Initialize() → dlopen(算法 .so)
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

    /// 算法入口函数指针 — 两种调用约定各占一个槽位，仅 m_activeSignature 对应者被使用。
    /// 用独立指针而非 union，避免别名歧义并简化健康检查。
    int (*m_calcFuncStringRef)(const std::string& input, std::string& output) = nullptr;
    int (*m_calcFuncCstr)(const char* input, char** output) = nullptr;
    CalcFuncSignature m_activeSignature = CalcFuncSignature::kStringRef;

    bool m_initialized = false;             ///< 是否已完成初始化

    /// 根据 m_activeSignature 分发调用到正确的函数指针
    int CallCalcFunc(const std::string& input, std::string& output);

    /// 在 dlopen 算法 .so 之前，source manifest.envScriptPath 指向的环境脚本，
    /// 将其导出的托管变量注入当前进程（setenv），并按脚本 unset 语义清退对应变量。
    /// 仅当 manifest.envScriptPath 非空时生效；失败仅告警，不阻断加载。
    int InjectRuntimeEnv();
};

}  // namespace dcp

#endif  // DCP_PLUGIN_MODEL_MANAGER_LOADER_GENERIC_DYLIB_PLUGIN_H

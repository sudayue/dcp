/**
 * @file IPlugin.h
 * @brief 插件统一接口定义
 *
 * 插件只需实现 IPlugin 接口并编译为动态库（.so），框架可根据配置选择：
 * - 进程内模式（PluginRuntimeDylib）：dlopen 直接调用，无隔离，延迟最低
 * - 进程外模式（PluginRuntimeManager + PluginHost）：posix_spawn 拉起通用宿主进程，brpc RPC 通信
 *
 * 使用 C ABI 工厂函数（DCPCreatePlugin / DCPDestroyPlugin）跨 .so 边界构造/析构，
 * 避免 C++ 名称修饰和编译器 ABI 差异问题。
 */

#ifndef DCP_COMMON_PLUGIN_IPLUGIN_H
#define DCP_COMMON_PLUGIN_IPLUGIN_H

#include <string>
#include <vector>

#include "PluginManifest.h"

namespace dcp {

/**
 * @brief 算法执行上下文（由框架填充）
 */
struct ExecutionContext {
    /** 请求唯一标识，对应 JobRuntime 中的 jobId */
    std::string requestId;
    /** 算法名，如 "bellhop-tl" */
    std::string algorithm;
    /** JSON 格式的算法输入参数 */
    std::string payloadJson;
    /** 超时时间（毫秒），0 表示使用默认值 */
    int timeoutMs = 0;
    /** 输出目录绝对路径 */
    std::string outputDir;
};

/**
 * @brief 算法执行结果（由插件填充）
 */
struct ExecutionResult {
    /** 结果码：0 成功，非零失败（复用 PluginConstants 错误码） */
    int code = 0;
    /** 人类可读的描述信息 */
    std::string message;
    /** 结果类型："json" / "text" / "file_ref" */
    std::string resultType;
    /** 结果数据（JSON/TEXT 时为实际内容，FILE_REF 时可为空） */
    std::string resultData;
    /** 结果文件名（FILE_REF 时有效） */
    std::string resultFilename;
    /** 结果文件绝对路径（FILE_REF 时有效） */
    std::string resultPath;
};

/**
 * @brief 插件统一接口
 *
 * 每个插件 .so 必须导出一个具体的 IPlugin 实现，并通过以下 C 链接函数暴露：
 * - DCPCreatePlugin() → IPlugin*
 * - DCPDestroyPlugin(IPlugin*) → void
 *
 * 生命周期：DCPCreatePlugin → Initialize → [Execute / IsHealthy] → Shutdown → DCPDestroyPlugin
 */
class IPlugin {
public:
    virtual ~IPlugin() = default;

    /**
     * @brief 返回插件元信息清单
     *
     * 框架通过此方法获取 plugin_id、version、algorithms 等信息，
     * 用于算法索引和 Handshake 校验。
     */
    virtual const PluginManifest& GetManifest() const = 0;

    /**
     * @brief 执行算法计算
     *
     * 框架保证 Execute 可重入（多线程并发调用），插件实现需自行处理线程安全。
     *
     * @param ctx 执行上下文（算法名、输入 JSON、输出目录等）
     * @param result 执行结果（输出参数，由插件填充）
     * @return 0 成功，非零失败（复用 PluginConstants 错误码）
     */
    virtual int Execute(const ExecutionContext& ctx, ExecutionResult* result) = 0;

    /**
     * @brief 健康检查
     *
     * @return true 插件正常，false 插件异常需要重启
     */
    virtual bool IsHealthy() const = 0;

    /**
     * @brief 一次性初始化，在 DCPCreatePlugin 之后、首次 Execute 之前调用一次
     *
     * 用于创建输出目录、预分配资源等只需执行一次的准备操作。
     *
     * @return 0 成功，非零表示初始化失败，框架将拒绝加载该插件
     */
    virtual int Initialize() = 0;
};

// ===== C ABI 工厂函数类型 =====
// 每个插件 .so 须导出这两个符号，框架通过 dlsym 获取后构造/析构 IPlugin 实例。

/**
 * @brief 创建插件实例
 * @param manifest 从 plugin.yaml 加载的清单，插件据此初始化自身元信息
 * @return 插件实例，nullptr 表示构造失败
 */
using CreatePluginFunc = IPlugin* (*)(const PluginManifest* manifest);

/** 销毁插件实例 */
using DestroyPluginFunc = void (*)(IPlugin* plugin);

}  // namespace dcp

/**
 * @brief 在插件 .cpp 中展开为 DCPCreatePlugin / DCPDestroyPlugin 的 C ABI 导出。
 *
 * 用法：DCP_EXPORT_PLUGIN(MyPlugin)   // MyPlugin 须实现 IPlugin 且接受 const PluginManifest& 构造
 */
#define DCP_EXPORT_PLUGIN(PluginClass)                              \
    extern "C" {                                                    \
    dcp::IPlugin* DCPCreatePlugin(const dcp::PluginManifest* manifest) { \
        if (!manifest) return nullptr;                              \
        return new dcp::PluginClass(*manifest);                     \
    }                                                               \
    void DCPDestroyPlugin(dcp::IPlugin* plugin) {                   \
        delete plugin;                                              \
    }                                                               \
    }

#endif  // DCP_COMMON_PLUGIN_IPLUGIN_H

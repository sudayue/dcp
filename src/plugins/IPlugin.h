/**
 * @file IPlugin.h
 * @brief 仓库内部 PluginHost 接口与插件清单数据结构
 *
 * 插件只需实现 IPlugin 接口并编译为动态库（.so），由通用宿主进程加载：
 * - PluginHost 进程：dlopen 加载 .so 构造 IPlugin，包装为 brpc 服务，启动后向 Worker 注册
 *
 * 使用 C ABI 工厂函数（DCPCreatePlugin / DCPDestroyPlugin）跨 .so 边界构造/析构，
 * 避免 C++ 名称修饰和编译器 ABI 差异问题。
 */

#ifndef DCP_COMMON_PLUGIN_IPLUGIN_H
#define DCP_COMMON_PLUGIN_IPLUGIN_H

#include <cstddef>
#include <string>
#include <vector>

namespace dcp {

/**
 * @brief 算法入口函数调用约定
 *
 * 声明算法 .so 导出的入口函数签名类型。由 model_info.json 或 plugin.yaml 中的
 * calc_func_signature 字段指定，默认 kStringRef（向后兼容）。
 */
enum class CalcFuncSignature
{
    kStringRef = 0,  ///< int (*)(const std::string& input, std::string& output)
    kCstr,           ///< int (*)(const char* input, char** output) — 算法 malloc 输出，调用方 free
};

/**
 * @brief 插件清单数据结构，字段与 plugin.yaml 对应。
 *
 * 纯数据契约：pluginBaseDir / libraryPath 不由 YAML 填写，由框架在成功解析
 * plugin.yaml 后填充。
 */
struct PluginManifest
{
    /** 与 Probe 返回的 runtime_version 一致 */
    std::string pluginVersion;
    /** 与 Worker、插件双方约定的协议版本号 */
    int protocolVersion = 0;
    /** 展示用名称 */
    std::string displayName;
    /** 动态库文件相对插件包根的路径（YAML 中 library），PluginHost 通过 dlopen 加载 */
    std::string library;
    /** 该插件提供的算法名，用于调度与 Execute 路由；全局不可重复 */
    std::vector<std::string> algorithms;
    /** Execute 等 RPC 的默认超时（毫秒） */
    int defaultTimeoutMs = 30000;
    /** 是否启用（预留，当前加载流程不做过滤） */
    bool enabled = true;
    /** 规范化后的插件包根目录绝对路径（plugin.yaml 所在目录） */
    std::string pluginBaseDir;
    /** library 解析后的绝对路径，用于 dlopen */
    std::string libraryPath;
    /** library 字段是否有效（YAML 中存在且文件可访问） */
    bool hasLibrary = false;
    // 资源限制（可选）
    int maxMemoryMb = 0;                        ///< 最大内存限制（MB），0 表示不限制
    int cpuShares = 0;                          ///< CPU 份额（cgroup cpu.shares），0 表示默认
    int numThreads = 1;                         ///< 默认计算线程数，入参未指定时使用
    int maxResultSizeMb = 32;                   ///< 结果大小上限（MB），超过则拒绝返回
    int maxConcurrency = 1;                     ///< 最大并发执行数，默认串行
    int maxQueueDepth = 64;                     ///< 等待执行队列深度
    size_t maxPayloadBytes = 16 * 1024 * 1024;  ///< 单请求载荷上限
    /** 算法入口函数名（extern "C" 导出），动态库算法加载流程通过 dlsym 获取函数指针 */
    std::string calcFunctionName;
    /** 算法入口函数调用约定，默认 string_ref（const std::string& 签名） */
    CalcFuncSignature calcFuncSignature = CalcFuncSignature::kStringRef;
};

/**
 * @brief 算法执行上下文（由框架填充）
 */
struct ExecutionContext
{
    /** 宿主实例内的单调递增执行序号（形如 exec-1、exec-2），用于插件侧日志关联 */
    std::string requestId;
    /** 算法名，如 "bellhop-tl" */
    std::string algorithm;
    /** JSON 格式的算法输入参数 */
    std::string payloadJson;
    /** 超时时间（毫秒），0 表示使用默认值 */
    int timeoutMs = 0;
};

/**
 * @brief 算法执行结果（由插件填充）
 */
struct ExecutionResult
{
    /** 结果码：0 成功，非零失败（使用 PluginConstants 共享结果码） */
    int code = 0;
    /** 人类可读的描述信息 */
    std::string message;
    /** 算法结果 JSON 文本，根节点必须为 object */
    std::string result;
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
class IPlugin
{
public:
    virtual ~IPlugin() = default;

    /**
     * @brief 返回插件调度路由 route_key
     *
     * 该接口保留给插件内部诊断；正式 Host 注册路由由宿主根据 plugin.db 身份生成，
     * 不接受插件自定义路由。
     */
    virtual std::string GetRouteKey() const = 0;

    /**
     * @brief 返回插件元信息清单
     *
     * 框架通过此方法获取 version、algorithms 等信息，
     * 用于算法索引和 Probe 校验。
     */
    virtual const PluginManifest& GetManifest() const = 0;

    /**
     * @brief 执行算法计算
     *
     * 框架默认串行调用；仅当清单显式提高 max_concurrency 后插件才需保证可重入。
     * 执行超时后整个 Runtime 故障隔离，算法真正结束前不复用实际执行槽，也不卸载动态库。
     * 停止或 RPC 返回不等于算法已结束；挂死算法由宿主进程的停止期限保障退出。
     *
     * @param ctx 执行上下文（算法名、输入 JSON、输出目录等）
     * @param result 执行结果（输出参数，由插件填充）
     * @return 0 成功，非零失败（使用 PluginConstants 共享结果码）
     */
    virtual int Execute(const ExecutionContext& ctx, ExecutionResult* result) = 0;

    /**
     * @brief 健康检查（预留接口，vtable 已随既有插件固化，不可移除）
     *
     * 当前框架的健康语义由 Worker 心跳超时与注册反探承担，本方法暂无运行时调用点。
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
#define DCP_EXPORT_PLUGIN(PluginClass)                                 \
    extern "C" {                                                       \
    dcp::IPlugin* DCPCreatePlugin(const dcp::PluginManifest* manifest) \
    {                                                                  \
        if (!manifest)                                                 \
            return nullptr;                                            \
        try {                                                          \
            return new dcp::PluginClass(*manifest);                    \
        } catch (...) {                                                \
            return nullptr;                                            \
        }                                                              \
    }                                                                  \
    void DCPDestroyPlugin(dcp::IPlugin* plugin)                        \
    {                                                                  \
        delete plugin;                                                 \
    }                                                                  \
    }

#endif  // DCP_COMMON_PLUGIN_IPLUGIN_H

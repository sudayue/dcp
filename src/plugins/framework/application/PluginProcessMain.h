#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_MAIN_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_MAIN_H

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "plugins/framework/api/Plugin.h"

namespace dcp {
class YamlReader;
}

namespace dcp::process {
class ManagedProcess;
}

namespace dcp::plugin {
/** @brief 为每次干净启动创建插件实体；资源仍由实体 InitializeResources 初始化。 */
using PluginCreator = std::function<std::unique_ptr<Plugin>(std::string& error)>;

enum class PluginCommandMode
{
    kServe,
    kInspect,
    kDescribeConfig,
    kVerify
};

enum class PluginInstanceFields
{
    kRequired,
    kOptional
};

/** @brief 插件选择的实例配置和算法资源策略，供 SDK 启动或诊断。 */
struct PluginLaunchOptions
{
    std::string component;  ///< 安装目录中的组件名。
    std::string adapter;    ///< 运维描述中的适配类型。
    std::string endpoint;
    std::string platformEndpoint;
    std::string instanceName;
    std::string logLevel = "INFO";
    bool logConsole = false;
    std::vector<std::filesystem::path> descriptionInputs;  ///< 插件读取的附加描述输入。
    std::optional<std::size_t> maxRunning;                 ///< 缺失时使用发布额度。
    std::optional<std::chrono::milliseconds> executionTimeout;
    std::size_t allowedThreads = 1;              ///< 传给算法执行上下文的线程额度。
    std::vector<std::string> enabledOperations;  ///< 空列表启用全部发布操作。
    std::vector<EnabledOperation> operationLimits;
};

/** @brief 从插件已读取的同一份 YAML 读取端点、实例名和日志选择。
 * fields 为 kRequired 时，缺少端点或实例名会抛异常。kOptional 用于允许缺省的诊断入口。
 */
PluginLaunchOptions ReadPluginLaunchOptions(
    const YamlReader& reader, std::string_view component, PluginInstanceFields fields = PluginInstanceFields::kRequired
);

/** @brief 返回相对安装根的实例专属数据目录。非法组件或实例名会抛异常。 */
std::filesystem::path PluginDataDirectory(const PluginLaunchOptions& options);

/** @brief 本次 CLI 选择与实际读取的描述输入；仅在入口回调内借用。 */
class PluginCommand final
{
public:
    PluginCommandMode mode = PluginCommandMode::kServe;
    std::string config;
    std::vector<std::string> descriptionInputs;

private:
    friend int RunPluginMain(int, char**, std::string_view, const std::function<int(PluginCommand&)>&);
    friend int RunPluginProcess(PluginLaunchOptions, PluginCreator, const PluginCommand*);
    process::ManagedProcess* m_management = nullptr;
};

/** @brief 解析公共 config/inspect/describe_config/verify 参数，统一受管进程、失败诊断和退出记录。
 * handler 读取插件业务配置并执行所选模式；诊断模式不建立受管运行会话。
 * 具体插件保留 inspect 的配置规则及业务诊断内容。返回 handler 退出码，异常返回 1。
 */
int RunPluginMain(int argc, char** argv, std::string_view component, const std::function<int(PluginCommand&)>& handler);

/** @brief 正式服务统一传输预算、信号、启动回滚和退出保障；command 从入口回调传入。
 * 返回 0 为正常退出、1 为启动失败、2 为运行故障；清理超期由退出保障失败退出。
 * command 为空适用于无受管会话的前台集成测试。
 */
int RunPluginProcess(PluginLaunchOptions options, PluginCreator creator, const PluginCommand* command = nullptr);

/** @brief 从发布与实例选择派生作者资源配置，不创建运行代次或输入信用。 */
PluginExecutionConfig PreparePluginExecution(const Plugin& plugin, const PluginLaunchOptions& options);
/** @brief 校验发布与实例关系并生成描述，不创建运行资源或虚构实例 ID。
 * fields 为 kRequired 时还校验正式监听端点。kOptional 保留允许省略实例地址的诊断入口。
 */
nlohmann::json DescribePluginConfiguration(
    const Plugin& plugin, const PluginLaunchOptions& options,
    PluginInstanceFields fields = PluginInstanceFields::kRequired
);
}  // namespace dcp::plugin
#endif

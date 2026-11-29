#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_MAIN_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_MAIN_H

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "PluginProcessOptions.h"
#include "plugins/framework/api/Plugin.h"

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

/** @brief 本次 CLI 选择与实际读取的描述输入；仅在入口回调内借用。 */
class PluginCommand final
{
public:
    PluginCommandMode mode = PluginCommandMode::kServe;
    std::string config;
    std::vector<std::string> descriptionInputs;

private:
    friend int RunPluginMain(int, char**, std::string_view, const std::function<int(PluginCommand&)>&);
    friend int RunPluginProcess(PluginProcessOptions, PluginCreator, const PluginCommand*);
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
int RunPluginProcess(PluginProcessOptions options, PluginCreator creator, const PluginCommand* command = nullptr);

/** @brief 从发布与实例选择派生作者资源配置，不创建运行代次或输入信用。 */
PluginExecutionConfig PreparePluginExecution(const Plugin& plugin, const PluginProcessOptions& options);
/** @brief 校验发布与实例关系并生成描述，不创建运行资源或虚构实例 ID。 */
nlohmann::json DescribePluginConfiguration(const Plugin& plugin, const PluginProcessOptions& options);
}  // namespace dcp::plugin
#endif

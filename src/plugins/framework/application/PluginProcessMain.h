#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_MAIN_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_MAIN_H

#include <initializer_list>
#include <string>

#include "PluginHostApp.h"

namespace dcp::plugin {
/** @brief 拒绝实例配置与显式公共 CLI 混用，并读取未由 CLI 覆盖的身份库和日志路径。
 * 插件特有路径、模式和配置仍由具体 Main 处理；不启动监听或加载算法。
 */
void ApplyPluginProcessConfig(
    const std::string& config, std::initializer_list<const char*> processFlags, std::string& pluginDb,
    std::string& logFile
);
/** @brief 正式服务模式共用传输预算、日志/信号、启动回滚和退出保障；加载器仍由具体 Main 提供。
 * 返回 0 为正常退出、1 为启动失败、2 为运行故障；清理超期由退出保障失败退出。
 */
int RunPluginProcess(PluginProcessOptions options, PluginCreator creator, const std::string& logFile);
}  // namespace dcp::plugin
#endif

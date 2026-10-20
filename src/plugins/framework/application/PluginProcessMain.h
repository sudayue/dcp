#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_MAIN_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_MAIN_H

#include <string>

#include "PluginHostApp.h"

namespace dcp::plugin {
/** @brief 正式服务模式共用传输预算、日志/信号、启动回滚和退出保障；加载器仍由具体 Main 提供。
 * 返回 0 为正常退出、1 为启动失败、2 为运行故障；清理超期由退出保障失败退出。
 */
int RunPluginProcess(PluginProcessOptions options, PluginCreator creator, const std::string& logFile);
}  // namespace dcp::plugin
#endif

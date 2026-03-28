/**
 * @file PluginProcessLauncher.h
 * @brief 插件进程拉起与回收辅助
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_PROCESS_LAUNCHER_H
#define DCP_COMMON_PLUGIN_PLUGIN_PROCESS_LAUNCHER_H

#include <sys/types.h>

#include <string>

namespace dcp {

class PluginProcessLauncher {
public:
    struct LaunchResult {
        pid_t pid = -1;
        std::string endpoint;
    };

    static bool Launch(const std::string& entryPath,
                       int startupTimeoutMs,
                       LaunchResult* result,
                       std::string* error);

    static void Terminate(pid_t pid);
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_PROCESS_LAUNCHER_H

/**
 * @file PluginProcessLauncher.h
 * @brief 插件进程拉起与回收辅助
 *
 * Launch 使用 posix_spawn 启动 entryPath，并固定传入
 * --listen_endpoint=localhost:0、--startup_notify_fd=<管道写端>。
 * 插件进程须在就绪后将实际监听地址（如 127.0.0.1:port）加换行写入该 fd，
 * 与本端 WaitForStartupMessage 读协议一致。
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_PROCESS_LAUNCHER_H
#define DCP_COMMON_PLUGIN_PLUGIN_PROCESS_LAUNCHER_H

#include <sys/types.h>

#include <string>

namespace dcp {

class PluginProcessLauncher {
public:
    /** 子进程 pid 与 Handshake 所用的 brpc endpoint（如 127.0.0.1:12345） */
    struct LaunchResult {
        pid_t pid = -1;
        std::string endpoint;
    };

    /**
     * 启动插件可执行文件并等待其通过管道上报 endpoint。
     * @param entryPath 可执行文件绝对路径
     * @param startupTimeoutMs 等待首行 endpoint 的超时
     * @param result 成功时写入 pid 与 endpoint
     * @param error 失败原因
     */
    static bool Launch(const std::string& entryPath,
                       int startupTimeoutMs,
                       LaunchResult* result,
                       std::string* error);

    /** 先 SIGTERM，短时轮询 waitpid；仍存活则 SIGKILL 并阻塞 waitpid */
    static void Terminate(pid_t pid);
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_PROCESS_LAUNCHER_H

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
#include <vector>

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
     * @param pluginBaseDir 插件包根目录（传递 --manifest_path 给子进程）
     * @param startupTimeoutMs 等待首行 endpoint 的超时
     * @param result 成功时写入 pid 与 endpoint
     * @param error 失败原因
     * @param extraArgs 额外命令行参数（如 --library=xxx），追加在 manifest_path 之后
     */
    static bool Launch(const std::string& entryPath,
                       const std::string& pluginBaseDir,
                       int startupTimeoutMs,
                       LaunchResult* result,
                       std::string* error,
                       const std::vector<std::string>& extraArgs = {});

    /**
     * @brief 终止子进程
     *
     * 先 SIGTERM，轮询 waitpid；超时后 SIGKILL 并阻塞 waitpid。
     *
     * @param pid 子进程 PID
     * @param graceTimeoutMs SIGTERM 优雅等待超时（毫秒），默认 1000ms
     */
    static void Terminate(pid_t pid, int graceTimeoutMs = 1000);

    /**
     * @brief 检测子进程是否存活
     *
     * 使用 waitpid(pid, WNOHANG) 检测，比 kill(pid, 0) 更可靠：
     * - 能正确检测僵尸进程（已退出但未回收）
     * - 能回收僵尸进程避免 pid 泄漏
     * - 返回 false 时 status 指针（非空）写入退出状态
     *
     * @param pid 子进程 PID
     * @param status 退出状态输出（可选），仅在返回 false 时有效
     * @return true 进程仍在运行，false 进程已退出（status 被设置）
     */
    static bool IsAlive(pid_t pid, int* status = nullptr);
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_PROCESS_LAUNCHER_H

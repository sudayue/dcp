/**
 * @file PluginProcessLauncher.h
 * @brief 插件进程拉起与回收辅助
 *
 * Launch 使用 posix_spawn 启动 entryPath，并固定传入位置参数：
 * argv[1]=listen_endpoint, argv[2]=startup_notify_fd, argv[3]=manifest_path, argv[4+]=extraArgs。
 * 插件进程须在就绪后将实际监听地址（如 127.0.0.1:port）加换行写入该 fd，
 * 与本端 WaitForStartupMessage 读协议一致。
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_PROCESS_LAUNCHER_H
#define DCP_COMMON_PLUGIN_PLUGIN_PROCESS_LAUNCHER_H

#include <sys/types.h>

#include <string>
#include <vector>

namespace dcp {
namespace PluginProcessLauncher {

/// 启动参数（一次性聚合，避免参数列表膨胀）
struct LaunchOptions {
    std::string entryPath;               ///< 可执行文件绝对路径
    std::string pluginBaseDir;           ///< 插件包根目录（传递 --manifest_path 给子进程）
    int startupTimeoutMs = 3000;         ///< 等待首行 endpoint 的超时（毫秒）
    std::vector<std::string> extraArgs;  ///< 额外位置参数（如 library 路径）

    /// 便捷工厂：设置 entryPath 和 pluginBaseDir，其余字段使用默认值
    static LaunchOptions ForEntry(std::string entry, std::string baseDir) {
        LaunchOptions opts;
        opts.entryPath = std::move(entry);
        opts.pluginBaseDir = std::move(baseDir);
        return opts;
    }
};

/// 启动结果：pid > 0 表示成功，此时 endpoint 有效；失败时 error 包含原因
struct LaunchResult {
    pid_t pid = -1;
    std::string endpoint;
    std::string error;

    /// 启动是否成功（pid > 0 即成功，避免空 error 的语义歧义）
    bool ok() const { return pid > 0; }
};

/**
 * 启动插件可执行文件并等待其通过管道上报 endpoint。
 *
 * 使用 posix_spawn 启动 options.entryPath，固定传入
 * --listen_endpoint=localhost:0、--startup_notify_fd=<管道写端>。
 * 插件进程须在就绪后将实际监听地址加换行写入该 fd。
 *
 * @return 启动结果：ok() 返回 true 表示成功（pid > 0），失败时 error 包含原因
 */
LaunchResult Launch(const LaunchOptions& options);

/**
 * @brief 终止子进程
 *
 * 先 SIGTERM，轮询 waitpid；超时后 SIGKILL 并阻塞 waitpid。
 *
 * @param pid 子进程 PID
 * @param graceTimeoutMs SIGTERM 优雅等待超时（毫秒），默认 1000ms
 */
void Terminate(pid_t pid, int graceTimeoutMs = 1000);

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
bool IsAlive(pid_t pid, int* status = nullptr);

}  // namespace PluginProcessLauncher
}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_PROCESS_LAUNCHER_H

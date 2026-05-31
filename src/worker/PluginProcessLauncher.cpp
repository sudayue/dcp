/**
 * @file PluginProcessLauncher.cpp
 * @brief 插件进程拉起与回收辅助实现
 *
 * 子进程收到 --startup_notify_fd 后应将一行「ip:port」写入该 fd（参见各插件 main）；
 * 本侧 ReadFirstLine 读首行（遇到换行即停止）作为 brpc endpoint。
 */

#include "PluginProcessLauncher.h"

#include <fcntl.h>
#include <spawn.h>
#include <signal.h>
#include <sys/poll.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

extern char** environ;

namespace dcp {
namespace {

/// 启动通知最大读取字节数（防止恶意/异常子进程导致 OOM）
constexpr size_t kMaxStartupLineBytes = 256;

/**
 * 从管道读取第一行：遇到 '\n' 即停止，忽略后续数据。
 * 协议约定子进程仅写入一行 endpoint，严格只读首行可防止意外多行输出干扰解析。
 * 有最大长度限制，防止恶意/异常子进程导致无界内存分配。
 */
std::string ReadFirstLine(int fd) {
    std::string line;
    line.reserve(kMaxStartupLineBytes);
    char c = 0;
    while (line.size() < kMaxStartupLineBytes) {
        const ssize_t n = read(fd, &c, 1);
        if (n > 0) {
            if (c == '\n') {
                break;
            }
            line += c;
            continue;
        }
        if (n == 0 || (n < 0 && errno != EINTR)) {
            break;
        }
    }
    // trim 尾部 \r 或 \0
    while (!line.empty() && (line.back() == '\r' || line.back() == '\0')) {
        line.pop_back();
    }
    return line;
}

bool WaitForStartupMessage(int fd,
                           pid_t pid,
                           int timeoutMs,
                           std::string* endpoint,
                           std::string* error) {
    pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLIN | POLLHUP;
    const int rc = poll(&pfd, 1, timeoutMs);
    if (rc < 0) {
        *error = "poll startup pipe failed: " + std::string(strerror(errno));
        return false;
    }
    if (rc == 0) {
        *error = "plugin startup timed out";
        return false;
    }

    *endpoint = ReadFirstLine(fd);
    if (!endpoint->empty()) {
        return true;
    }

    int status = 0;
    const pid_t waitRc = waitpid(pid, &status, WNOHANG);
    if (waitRc == pid) {
        *error = "plugin exited before reporting endpoint";
    } else {
        *error = "plugin reported empty endpoint";
    }
    return false;
}

}  // namespace

bool PluginProcessLauncher::Launch(const std::string& entryPath,
                                   const std::string& pluginBaseDir,
                                   int startupTimeoutMs,
                                   LaunchResult* result,
                                   std::string* error,
                                   const std::vector<std::string>& extraArgs) {
    if (result == nullptr || error == nullptr) {
        return false;
    }

    int pipefd[2] = {-1, -1};
    if (pipe(pipefd) != 0) {
        *error = "pipe failed: " + std::string(strerror(errno));
        return false;
    }

    const int readFd = pipefd[0];
    const int writeFd = pipefd[1];
    fcntl(readFd, F_SETFD, FD_CLOEXEC);

    // 子进程继承 writeFd，启动后写入实际监听地址；父进程仅保留 readFd 等待首行。
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addclose(&actions, readFd);

    std::vector<std::string> argsStorage;
    argsStorage.push_back(entryPath);
    argsStorage.push_back("--listen_endpoint=localhost:0");
    argsStorage.push_back("--startup_notify_fd=" + std::to_string(writeFd));
    if (!pluginBaseDir.empty()) {
        argsStorage.push_back("--manifest_path=" + pluginBaseDir);
    }
    for (const auto& arg : extraArgs) {
        argsStorage.push_back(arg);
    }

    std::vector<char*> argv;
    argv.reserve(argsStorage.size() + 1);
    for (auto& arg : argsStorage) {
        argv.push_back(arg.data());
    }
    argv.push_back(nullptr);

    pid_t pid = -1;
    const int spawnRc = posix_spawn(&pid, entryPath.c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(writeFd);
    if (spawnRc != 0) {
        close(readFd);
        *error = "posix_spawn failed: " + std::string(strerror(spawnRc));
        return false;
    }

    std::string endpoint;
    const bool ok = WaitForStartupMessage(readFd, pid, startupTimeoutMs, &endpoint, error);
    close(readFd);
    if (!ok) {
        Terminate(pid);
        return false;
    }

    result->pid = pid;
    result->endpoint = endpoint;
    return true;
}

void PluginProcessLauncher::Terminate(pid_t pid, int graceTimeoutMs) {
    if (pid <= 0) {
        return;
    }

    kill(pid, SIGTERM);

    constexpr int kPollIntervalMs = 50;
    const int maxIterations = graceTimeoutMs / kPollIntervalMs;
    for (int i = 0; i < maxIterations; ++i) {
        int status = 0;
        const pid_t rc = waitpid(pid, &status, WNOHANG);
        if (rc == pid) {
            return;  // 子进程已正常退出
        }
        if (rc < 0 && errno == ECHILD) {
            return;  // 子进程已被其他路径回收
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(kPollIntervalMs));
    }
    // 超时后强制杀死
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
}

bool PluginProcessLauncher::IsAlive(pid_t pid, int* status) {
    if (pid <= 0) {
        return false;
    }
    int ws = 0;
    const pid_t rc = waitpid(pid, &ws, WNOHANG);
    if (rc == pid) {
        // 进程已退出，ws 包含退出状态
        if (status) *status = ws;
        return false;
    }
    if (rc == 0) {
        // 进程仍在运行
        return true;
    }
    // rc == -1: ECHILD (不是当前进程的子进程，或已回收)
    if (status) *status = 0;
    return false;
}

}  // namespace dcp

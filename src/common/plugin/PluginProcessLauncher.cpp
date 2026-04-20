/**
 * @file PluginProcessLauncher.cpp
 * @brief 插件进程拉起与回收辅助实现
 *
 * 子进程收到 --startup_notify_fd 后应将一行「ip:port」写入该 fd（参见各插件 main）；
 * 本侧 ReadPipeLine 读首行作为 brpc endpoint。
 */

#include "PluginProcessLauncher.h"

#include <fcntl.h>
#include <spawn.h>
#include <signal.h>
#include <sys/poll.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <string>
#include <vector>

extern char** environ;

namespace dcp {
namespace {

std::string ReadPipeLine(int fd) {
    std::string data;
    char buf[256];
    while (true) {
        const ssize_t n = read(fd, buf, sizeof(buf));
        if (n > 0) {
            data.append(buf, static_cast<size_t>(n));
            continue;
        }
        if (n == 0 || (n < 0 && errno != EINTR)) {
            break;
        }
    }
    while (!data.empty() && (data.back() == '\n' || data.back() == '\r' || data.back() == '\0')) {
        data.pop_back();
    }
    return data;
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

    *endpoint = ReadPipeLine(fd);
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
                                   int startupTimeoutMs,
                                   LaunchResult* result,
                                   std::string* error) {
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

void PluginProcessLauncher::Terminate(pid_t pid) {
    if (pid <= 0) {
        return;
    }

    kill(pid, SIGTERM);
    for (int i = 0; i < 20; ++i) {
        int status = 0;
        const pid_t rc = waitpid(pid, &status, WNOHANG);
        if (rc == pid) {
            return;
        }
        usleep(50 * 1000);
    }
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

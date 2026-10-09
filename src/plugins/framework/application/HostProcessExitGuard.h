/**
 * @file HostProcessExitGuard.h
 * @brief 仅供宿主进程入口使用的独立退出保障
 */
#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_HOST_PROCESS_EXIT_GUARD_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_HOST_PROCESS_EXIT_GUARD_H

#include <cstdlib>
#include <memory>
#include <thread>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

#include "plugins/framework/execution/PluginShutdown.h"

namespace dcp::plugin {

/** @brief 独立线程不等待宿主锁、RPC Join 或执行器析构，超期直接失败退出 */
class HostProcessExitGuard
{
public:
    explicit HostProcessExitGuard(std::shared_ptr<PluginShutdown> shutdown)
        : m_shutdown(std::move(shutdown))
        , m_thread([shutdown = m_shutdown] {
            if (shutdown->WaitForExpiry()) {
                Fail();
            }
        })
    {
    }

    /** @brief 两类入口与独立监视线程共用的超期故障记录和失败退出路径 */
    [[noreturn]] static void Fail()
    {
        constexpr char message[] = "插件清理超过停止期限，强制失败退出\n";
        // 尽力写入；不因日志组件锁、输出管道满或写入失败而延迟进程退出。
        const int flags = fcntl(STDERR_FILENO, F_GETFL);
        if (flags >= 0 && fcntl(STDERR_FILENO, F_SETFL, flags | O_NONBLOCK) == 0) {
            const ssize_t bytesWritten = ::write(STDERR_FILENO, message, sizeof(message) - 1);
            (void)bytesWritten;
        }
        std::_Exit(2);
    }

    ~HostProcessExitGuard()
    {
        m_shutdown->Complete();
        m_thread.join();
    }

    HostProcessExitGuard(const HostProcessExitGuard&) = delete;
    HostProcessExitGuard& operator=(const HostProcessExitGuard&) = delete;

private:
    std::shared_ptr<PluginShutdown> m_shutdown;
    std::thread m_thread;
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_APPLICATION_HOST_PROCESS_EXIT_GUARD_H

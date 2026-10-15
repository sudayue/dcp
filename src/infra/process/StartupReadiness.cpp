#include "StartupReadiness.h"

#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <system_error>

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

namespace dcp::process {
StartupReadiness::StartupReadiness()
{
    const auto* value = std::getenv("DCP_READY_FD");
    if (value == nullptr) {
        return;
    }
    int descriptor = -1;
    const auto* end = value + std::strlen(value);
    const auto parsed = std::from_chars(value, end, descriptor);
    if (parsed.ec != std::errc{} || parsed.ptr != end || descriptor < 3) {
        throw std::invalid_argument("DCP_READY_FD 必须是大于等于 3 的管道描述符");
    }
    struct stat metadata
    {
    };
    const int flags = ::fcntl(descriptor, F_GETFL);
    if (::fstat(descriptor, &metadata) != 0 || !S_ISFIFO(metadata.st_mode) || flags < 0 ||
        (flags & O_ACCMODE) == O_RDONLY) {
        throw std::invalid_argument("DCP_READY_FD 必须指向已打开的可写管道");
    }
    m_descriptor = file::UniqueFileDescriptor(descriptor);
    if (::fcntl(descriptor, F_SETFD, FD_CLOEXEC) != 0 || ::fcntl(descriptor, F_SETFL, flags | O_NONBLOCK) != 0) {
        throw std::runtime_error("启动观察管道无法设置有界写入与 exec 关闭策略");
    }
}

bool StartupReadiness::Enabled() const noexcept
{
    return m_descriptor.Get() >= 0;
}

void StartupReadiness::Notify()
{
    if (!Enabled()) {
        return;
    }
    // 观察者可能已退出；仅在本线程写入期间阻断 SIGPIPE，不改变业务线程的信号策略。
    sigset_t blocked;
    sigset_t previous;
    sigset_t pending;
    ::sigemptyset(&blocked);
    ::sigaddset(&blocked, SIGPIPE);
    if (::pthread_sigmask(SIG_BLOCK, &blocked, &previous) != 0) {
        throw std::runtime_error("启动就绪写入无法保护 SIGPIPE");
    }
    ::sigpending(&pending);
    const bool alreadyPending = ::sigismember(&pending, SIGPIPE) == 1;
    constexpr char kReady[] = "READY\n";
    ssize_t written;
    do {
        written = ::write(m_descriptor.Get(), kReady, sizeof(kReady) - 1);
    } while (written < 0 && errno == EINTR);
    const int failure = errno;
    if (written < 0 && failure == EPIPE && !alreadyPending) {
        const struct timespec immediate
        {
        };
        static_cast<void>(::sigtimedwait(&blocked, nullptr, &immediate));
    }
    static_cast<void>(::pthread_sigmask(SIG_SETMASK, &previous, nullptr));
    m_descriptor.Close();
    if (written != static_cast<ssize_t>(sizeof(kReady) - 1)) {
        throw std::runtime_error("启动就绪管道写入失败：" + std::string(std::strerror(failure)));
    }
}
}  // namespace dcp::process

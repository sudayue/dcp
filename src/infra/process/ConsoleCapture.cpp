#include "ConsoleCapture.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <poll.h>
#include <stdexcept>
#include <string>

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

namespace dcp::process {
namespace {
void CheckFile(const std::filesystem::path& path)
{
    struct stat value
    {
    };
    if (::lstat(path.c_str(), &value) == 0) {
        if (!S_ISREG(value.st_mode)) {
            throw std::runtime_error("console 日志必须为普通文件");
        }
    } else if (errno != ENOENT) {
        throw std::runtime_error("无法核验 console 日志");
    }
}
}  // namespace

ConsoleCapture::ConsoleCapture(std::filesystem::path path, std::size_t maxBytes, int backups)
    : m_path(std::move(path))
    , m_maxBytes(maxBytes)
    , m_backups(backups)
{
    if (m_maxBytes == 0 || m_backups < 1) {
        throw std::invalid_argument("console 日志容量和归档份数必须为正");
    }
    std::filesystem::create_directories(m_path.parent_path());
    CheckFile(m_path);
    std::array<int, 2> pipe{};
    if (::pipe2(pipe.data(), O_CLOEXEC) != 0) {
        throw std::runtime_error("无法建立 console 管道");
    }
    m_read = file::UniqueFileDescriptor(pipe[0]);
    file::UniqueFileDescriptor pipeWrite(pipe[1]);
    m_stdout = file::UniqueFileDescriptor(::fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3));
    m_stderr = file::UniqueFileDescriptor(::fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 3));
    if (m_stdout.Get() < 0 || m_stderr.Get() < 0 || ::dup2(pipeWrite.Get(), STDOUT_FILENO) < 0 ||
        ::dup2(pipeWrite.Get(), STDERR_FILENO) < 0) {
        if (m_stdout.Get() >= 0) {
            static_cast<void>(::dup2(m_stdout.Get(), STDOUT_FILENO));
        }
        if (m_stderr.Get() >= 0) {
            static_cast<void>(::dup2(m_stderr.Get(), STDERR_FILENO));
        }
        throw std::runtime_error("无法接管 console 输出");
    }
    pipeWrite.Close();
    try {
        m_thread = std::thread(&ConsoleCapture::Capture, this);
    } catch (...) {
        static_cast<void>(::dup2(m_stdout.Get(), STDOUT_FILENO));
        static_cast<void>(::dup2(m_stderr.Get(), STDERR_FILENO));
        throw;
    }
}

ConsoleCapture::~ConsoleCapture()
{
    std::fflush(nullptr);
    static_cast<void>(::dup2(m_stdout.Get(), STDOUT_FILENO));
    static_cast<void>(::dup2(m_stderr.Get(), STDERR_FILENO));
    m_stopping = true;
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void ConsoleCapture::Write(const char* data, std::size_t size)
{
    while (size != 0) {
        CheckFile(m_path);
        auto current = std::filesystem::exists(m_path) ? std::filesystem::file_size(m_path) : 0;
        if (current >= m_maxBytes) {
            for (int index = m_backups; index > 0; --index) {
                const auto from =
                    index == 1 ? m_path : std::filesystem::path(m_path.string() + "." + std::to_string(index - 1));
                const auto to = std::filesystem::path(m_path.string() + "." + std::to_string(index));
                CheckFile(from);
                CheckFile(to);
                if (std::filesystem::exists(from)) {
                    std::filesystem::rename(from, to);
                }
            }
            current = 0;
        }
        const file::UniqueFileDescriptor file(
            ::open(m_path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0640)
        );
        if (file.Get() < 0) {
            throw std::runtime_error("无法写入 console 日志");
        }
        const auto count = std::min(size, m_maxBytes - static_cast<std::size_t>(current));
        const auto written = ::write(file.Get(), data, count);
        const int failure = errno;
        if (written < 0 && failure == EINTR) {
            continue;
        }
        if (written <= 0) {
            throw std::runtime_error("console 日志写入失败");
        }
        data += written;
        size -= static_cast<std::size_t>(written);
    }
}

void ConsoleCapture::Capture() noexcept
{
    std::array<char, 64U * 1024U> buffer{};
    bool failed = false;
    auto stoppingAt = std::chrono::steady_clock::time_point::max();
    while (true) {
        if (m_stopping && stoppingAt == std::chrono::steady_clock::time_point::max()) {
            stoppingAt = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        }
        if (std::chrono::steady_clock::now() >= stoppingAt) {
            return;
        }
        pollfd descriptor{m_read.Get(), POLLIN, 0};
        const auto available = ::poll(&descriptor, 1, 100);
        if (available < 0 && errno == EINTR) {
            continue;
        }
        if (available <= 0) {
            if (m_stopping || available < 0) {
                return;
            }
            continue;
        }
        const auto count = ::read(m_read.Get(), buffer.data(), buffer.size());
        if (count <= 0) {
            if (count < 0 && errno == EINTR) {
                continue;
            }
            return;
        }
        if (!failed) {
            try {
                Write(buffer.data(), static_cast<std::size_t>(count));
            } catch (...) {
                failed = true;
                constexpr char kFailure[] = "console 日志写入失败，停止本次进程\n";
                const auto diagnosticWritten = ::write(m_stderr.Get(), kFailure, sizeof(kFailure) - 1);
                static_cast<void>(diagnosticWritten);
                static_cast<void>(::kill(::getpid(), SIGTERM));
            }
        }
    }
}
}  // namespace dcp::process

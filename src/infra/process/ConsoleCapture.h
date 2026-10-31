#ifndef DCP_INFRA_PROCESS_CONSOLE_CAPTURE_H
#define DCP_INFRA_PROCESS_CONSOLE_CAPTURE_H

#include <atomic>
#include <filesystem>
#include <thread>

#include "infra/file/UniqueFileDescriptor.h"

namespace dcp::process {
/** @brief 本进程拥有的有界 stdout/stderr 采集，进程监督器退出不关闭日志读端。 */
class ConsoleCapture final
{
public:
    explicit ConsoleCapture(std::filesystem::path path, std::size_t maxBytes = 50U * 1024U * 1024U, int backups = 5);
    ~ConsoleCapture();
    ConsoleCapture(const ConsoleCapture&) = delete;
    ConsoleCapture& operator=(const ConsoleCapture&) = delete;

private:
    void Capture() noexcept;
    void Write(const char* data, std::size_t size);
    std::filesystem::path m_path;
    std::size_t m_maxBytes;
    int m_backups;
    file::UniqueFileDescriptor m_read;
    file::UniqueFileDescriptor m_stdout;
    file::UniqueFileDescriptor m_stderr;
    std::atomic<bool> m_stopping{false};
    std::thread m_thread;
};
}  // namespace dcp::process
#endif

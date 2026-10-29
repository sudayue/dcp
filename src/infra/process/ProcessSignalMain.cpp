#include <cerrno>
#include <charconv>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "ProcessIdentity.h"
#include "infra/file/UniqueFileDescriptor.h"

namespace {
std::string ReadText(const std::string& path)
{
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("无法读取强制终止身份");
    }
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
}  // namespace

int main()
{
    try {
        std::string data;
        char character = 0;
        while (std::cin.get(character)) {
            data.push_back(character);
            if (data.size() > 64U * 1024U) {
                throw std::invalid_argument("强制终止输入超过容量");
            }
        }
        const auto request = nlohmann::json::parse(data);
        auto boot = ReadText("/proc/sys/kernel/random/boot_id");
        while (!boot.empty() && boot.back() == '\n') {
            boot.pop_back();
        }
        if (request.at("boot_id") != boot) {
            throw std::invalid_argument("不允许操作其他系统启动中的进程");
        }
#if defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal)
        std::vector<dcp::file::UniqueFileDescriptor> processes;
        for (const auto& process : request.at("processes")) {
            if (!process.at("pid").is_number_integer() || process.at("pid").is_boolean()) {
                throw std::invalid_argument("进程号必须为正整数");
            }
            const auto rawPid = process.at("pid").get<std::int64_t>();
            if (rawPid <= 1 || rawPid > std::numeric_limits<int>::max() || rawPid == ::getpid()) {
                throw std::invalid_argument("强制终止目标非法");
            }
            const auto pid = static_cast<int>(rawPid);
            const auto text = process.at("start_ticks").get<std::string>();
            std::uint64_t ticks = 0;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), ticks);
            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || ticks == 0) {
                throw std::invalid_argument("进程启动 tick 必须为正整数文本");
            }
            const auto path = "/proc/" + std::to_string(pid) + "/stat";
            dcp::file::UniqueFileDescriptor descriptor(static_cast<int>(::syscall(SYS_pidfd_open, pid, 0)));
            if (descriptor.Get() < 0) {
                if (errno == ESRCH) {
                    continue;
                }
                throw std::runtime_error("内核或权限不支持稳定进程句柄，拒绝裸 PID 强杀");
            }
            try {
                if (dcp::process::ParseProcessStartTicks(ReadText(path)) != ticks) {
                    throw std::invalid_argument("强制终止进程代次不匹配");
                }
            } catch (const std::runtime_error&) {
                if (::access(path.c_str(), F_OK) != 0 && errno == ENOENT) {
                    continue;
                }
                throw;
            }
            processes.push_back(std::move(descriptor));
        }
        for (const auto& process : processes) {
            if (::syscall(SYS_pidfd_send_signal, process.Get(), SIGKILL, nullptr, 0) != 0 && errno != ESRCH) {
                throw std::runtime_error("稳定句柄强制终止失败");
            }
        }
        return 0;
#else
        throw std::runtime_error("构建平台不提供稳定进程句柄，拒绝裸 PID 强杀");
#endif
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

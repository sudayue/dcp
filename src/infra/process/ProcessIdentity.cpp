#include "ProcessIdentity.h"

#include <charconv>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>

#include <unistd.h>

namespace dcp::process {
std::uint64_t ParseProcessStartTicks(std::string_view stat)
{
    // comm 可包含空格、换行及右括号，须从最后一个右括号之后定位字段 3。
    const auto end = stat.rfind(')');
    if (end == std::string_view::npos) {
        throw std::invalid_argument("进程 stat 缺少 comm 结束位置");
    }
    std::istringstream fields{std::string(stat.substr(end + 1))};
    std::string value;
    for (int field = 3; field <= 22; ++field) {
        if (!(fields >> value)) {
            throw std::invalid_argument("进程 stat 缺少启动 tick 字段");
        }
    }
    std::uint64_t ticks = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), ticks);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || ticks == 0) {
        throw std::invalid_argument("进程启动 tick 无效");
    }
    return ticks;
}
ProcessIdentity ReadCurrentProcessIdentity()
{
    std::ifstream input("/proc/self/stat");
    if (!input) {
        throw std::runtime_error("无法读取本机进程身份 /proc/self/stat");
    }
    const std::string stat{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    if (input.bad()) {
        throw std::runtime_error("本机进程 stat 未完整读取");
    }
    return {static_cast<int>(getpid()), ParseProcessStartTicks(stat)};
}
}  // namespace dcp::process
